// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the GPU module turns NVML's answers into a GPU's live figures
// (src/device/gpu/backend/nvml.h). NVML is the driver's library that says how
// busy and how hot a GPU is. A test cannot make a real GPU hot. So fakes of
// NVML's calls stand for the driver, and give the answers that each test sets:
// - the VRAM in use and in all, as NVML gives them;
// - each clock event reason, as thermal, power or no slowdown;
// - the share busy, from NVML's utilization;
// - the share throttled, from the growth of the larger of the power and thermal
//   times held between two reads;
// - the share of other processes, the mean of each one's samples, left out when
//   umbra's process is not among the GPU's compute processes;
// - every figure absent without NVML, for a GPU NVML does not find, and for a
//   call that fails.

#include "nvml.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::device::gpu::backend {
namespace {

using std::chrono::milliseconds;
using std::chrono::nanoseconds;

// The PCI address of the one GPU the fakes know.
constexpr const char* kBusId = "0000:01:00.0";
// umbra's process, as the tests name it.
constexpr unsigned int kUmbra = 100;

// What the fakes answer. Each `_result` is the code that a call returns, and
// the member after it what the call gives.
struct FakeDriver {
  int memory_result = kNvmlSuccess;
  int reasons_result = kNvmlSuccess;
  // The clock event reasons, one bit each.
  std::uint64_t reasons = 0;
  int utilization_result = kNvmlSuccess;
  // The percent of the time a kernel ran.
  unsigned int busy = 0;
  int violation_result = kNvmlSuccess;
  // The total time that each limit held the GPU, in nanoseconds.
  std::uint64_t power_held = 0;
  std::uint64_t thermal_held = 0;
  int samples_result = kNvmlSuccess;
  std::vector<NvmlProcessSample> samples = {};
  // The PIDs of the GPU's compute processes.
  std::vector<unsigned int> computing = {};
};

// The driver the fakes read. Each test sets it first.
FakeDriver& Driver() {
  static FakeDriver driver;
  return driver;
}

// Any non-null pointer stands for the one GPU; only the fakes read it.
NvmlGpu* TheGpu() {
  static int gpu = 0;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): opaque.
  return reinterpret_cast<NvmlGpu*>(&gpu);
}

// Finds the one GPU by its address, and no other.
int FindGpu(const char* bus_id, NvmlHandle* handle) {
  if (std::string(bus_id) != kBusId) {
    return 1;
  }
  handle->gpu = TheGpu();
  return kNvmlSuccess;
}

// Gives 16,000 bytes of VRAM, of which 4,000 are in use.
int Memory(NvmlGpu* /*gpu*/, NvmlMemory* memory) {
  memory->total = 16'000;
  memory->used = 4'000;
  memory->free = 12'000;
  return Driver().memory_result;
}

// Gives the reasons that the test set.
// NOLINTNEXTLINE(google-runtime-int): NVML's type.
int Reasons(NvmlGpu* /*gpu*/, unsigned long long* reasons) {
  *reasons = Driver().reasons;
  return Driver().reasons_result;
}

// Gives the percent busy that the test set.
int Utilization(NvmlGpu* /*gpu*/, NvmlUtilization* utilization) {
  utilization->gpu = Driver().busy;
  return Driver().utilization_result;
}

// Gives the time that the limit `policy` held the GPU.
int Violation(NvmlGpu* /*gpu*/, int policy, NvmlViolationTime* time) {
  time->violation_time =
      policy == kPowerPolicy ? Driver().power_held : Driver().thermal_held;
  return Driver().violation_result;
}

// Copies `entries` into `into` as NVML does: the count alone when `into`
// is null, or too small for them.
template <typename Entry>
int Listed(const std::vector<Entry>& entries, Entry* UMBRA_NULLABLE into,
           unsigned int* count) {
  const unsigned int room = *count;
  *count = static_cast<unsigned int>(entries.size());
  if (into == nullptr || room < entries.size()) {
    return entries.empty() ? kNvmlSuccess : kNvmlInsufficientSize;
  }
  // SAFETY: NVML's caller gives a buffer of `room` entries.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<Entry> buffer(into, room);
  UMBRA_UNSAFE_BUFFER_END
  std::ranges::copy(entries, buffer.begin());
  return kNvmlSuccess;
}

// Gives the process samples of the test, whatever time is asked for.
int Samples(NvmlGpu* /*gpu*/, NvmlProcessSample* UMBRA_NULLABLE samples,
            unsigned int* count,
            // NOLINTNEXTLINE(google-runtime-int): NVML's type.
            unsigned long long /*last_seen*/) {
  if (Driver().samples_result != kNvmlSuccess) {
    return Driver().samples_result;
  }
  return Listed(Driver().samples, samples, count);
}

// Lists the compute processes of the test.
int Computing(NvmlGpu* /*gpu*/, unsigned int* count,
              NvmlProcessInfo* UMBRA_NULLABLE processes) {
  std::vector<NvmlProcessInfo> listed;
  for (const unsigned int pid : Driver().computing) {
    listed.push_back({.pid = pid,
                      .used_gpu_memory = 0,
                      .gpu_instance_id = 0,
                      .compute_instance_id = 0});
  }
  return Listed(listed, processes, count);
}

// The table of the fakes, in place of the calls of a loaded NVML.
constexpr NvmlCalls kFakes{
    .gpu_by_bus_id = FindGpu,
    .memory = Memory,
    .clock_reasons = Reasons,
    .utilization = Utilization,
    .violation = Violation,
    .process_utilization = Samples,
    .compute_processes = Computing,
};

// A read `after` past a fixed instant.
NvmlReadTime At(milliseconds after) {
  return {
      .steady =
          std::chrono::steady_clock::time_point(std::chrono::hours(1) + after),
      .wall =
          std::chrono::system_clock::time_point(std::chrono::hours(1) + after)};
}

// A sample of process `pid` that ran kernels `sm` percent of its period.
NvmlProcessSample Sample(unsigned int pid, unsigned int sm) {
  return {.pid = pid,
          .time_stamp = 0,
          .sm = sm,
          .memory = 0,
          .encoder = 0,
          .decoder = 0};
}

// One read of a fresh meter at the fixed instant.
base::machine::LiveFigures ReadOnce(const NvmlCalls* UMBRA_NULLABLE calls,
                                    const char* bus_id = kBusId) {
  const NvmlMeter meter(kUmbra);
  return meter.Read(calls, bus_id, At(milliseconds(0)));
}

// The VRAM in use and in all are the bytes that NVML gives. With no reason to
// slow down, the GPU has no slowdown.
TEST(NvmlTest, ReadsTheVramInUseAndInAll) {
  Driver() = {};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.memory_used, base::quantity::Bytes(4'000));
  EXPECT_EQ(figures.memory_total, base::quantity::Bytes(16'000));
  EXPECT_EQ(figures.slowdown, base::machine::Slowdown::kNone);
}

// The thermal reasons are thermal, the power cap and the power brake are
// power, and the rest, the GPU idle among them, are no slowdown.
TEST(NvmlTest, NamesEachReasonThermalPowerOrNone) {
  EXPECT_EQ(SlowdownOf(kSoftwareThermal), base::machine::Slowdown::kThermal);
  EXPECT_EQ(SlowdownOf(kHardwareThermal), base::machine::Slowdown::kThermal);
  EXPECT_EQ(SlowdownOf(kSoftwarePowerCap), base::machine::Slowdown::kPower);
  EXPECT_EQ(SlowdownOf(kHardwarePowerBrake), base::machine::Slowdown::kPower);
  EXPECT_EQ(SlowdownOf(kHardwareThermal | kSoftwarePowerCap),
            base::machine::Slowdown::kThermal);
  // GPU idle, then the hardware slowdown NVML does not explain.
  EXPECT_EQ(SlowdownOf(0x1), base::machine::Slowdown::kNone);
  EXPECT_EQ(SlowdownOf(0x8), base::machine::Slowdown::kNone);
  EXPECT_EQ(SlowdownOf(0), base::machine::Slowdown::kNone);
}

// A read asks NVML for the reasons, and names the slowdown they say: the power
// cap is power.
TEST(NvmlTest, ReadsTheSlowdownOfTheReasons) {
  Driver() = {.reasons = kSoftwarePowerCap};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.slowdown, base::machine::Slowdown::kPower);
}

// NVML gives the share busy in percent: 88 is 0.88 of the time.
TEST(NvmlTest, ReadsTheShareBusyOfTheUtilization) {
  Driver() = {.busy = 88};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.busy, base::quantity::FromHundredths(88));
}

// 300 ms held by power and 100 ms by heat in one second: the two may hold
// at once, so the GPU was throttled 30% of the time. The first read has no
// share yet.
TEST(NvmlTest, ReadsTheShareThrottledBetweenTwoReads) {
  Driver() = {.power_held = 1'000'000'000, .thermal_held = 500'000'000};
  const NvmlMeter meter(kUmbra);
  const base::machine::LiveFigures first =
      meter.Read(&kFakes, kBusId, At(milliseconds(0)));
  Driver().power_held += 300'000'000;
  Driver().thermal_held += 100'000'000;
  const base::machine::LiveFigures second =
      meter.Read(&kFakes, kBusId, At(milliseconds(1000)));

  EXPECT_EQ(first.throttled, std::nullopt);
  ASSERT_TRUE(second.throttled.has_value());
  EXPECT_FLOAT_EQ(second.throttled->Value(), 0.3F);
}

// When NVML cannot say how long the limits held the GPU, the share throttled
// stays absent, even at the second read.
TEST(NvmlTest, LeavesOutTheShareThrottledWithoutTheTimesHeld) {
  Driver() = {.violation_result = 3};
  const NvmlMeter meter(kUmbra);
  static_cast<void>(meter.Read(&kFakes, kBusId, At(milliseconds(0))));
  const base::machine::LiveFigures figures =
      meter.Read(&kFakes, kBusId, At(milliseconds(1000)));

  EXPECT_EQ(figures.throttled, std::nullopt);
}

// Process 7 ran kernels 10% and 20% of its two periods, process 8 5%, and
// umbra's own 80%: the others took 20% of the GPU.
TEST(NvmlTest, SumsTheMeanSharesOfTheOtherProcesses) {
  Driver() = {.samples = {Sample(7, 10), Sample(kUmbra, 80), Sample(7, 20),
                          Sample(8, 5)},
              .computing = {7, kUmbra, 8}};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  ASSERT_TRUE(figures.others.has_value());
  EXPECT_FLOAT_EQ(figures.others->Value(), 0.2F);
}

// NVML says that no process ran in the last second.
TEST(NvmlTest, ReadsNoOthersWithoutSamples) {
  Driver() = {.samples_result = kNvmlNotFound, .computing = {kUmbra}};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.others, base::quantity::Fraction());
}

// In a container, NVML names the processes by the host's PIDs, and umbra's
// PID is not among them: the share is left out, not counted as others'.
TEST(NvmlTest, LeavesOutTheOthersWhenNvmlCannotTellTheProcessesApart) {
  Driver() = {.samples = {Sample(4321, 90)}, .computing = {4321}};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.others, std::nullopt);
}

// Without NVML, every figure is absent.
TEST(NvmlTest, ReadsNothingWithoutNvml) {
  const base::machine::LiveFigures figures = ReadOnce(nullptr);

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.memory_total, std::nullopt);
  EXPECT_EQ(figures.slowdown, std::nullopt);
  EXPECT_EQ(figures.busy, std::nullopt);
  EXPECT_EQ(figures.others, std::nullopt);
}

// A GPU at an address that NVML does not know has no figures, and never those
// of another GPU.
TEST(NvmlTest, ReadsNothingOfAGpuNvmlDoesNotFind) {
  Driver() = {.busy = 50, .computing = {kUmbra}};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes, "0000:02:00.0");

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.memory_total, std::nullopt);
  EXPECT_EQ(figures.slowdown, std::nullopt);
  EXPECT_EQ(figures.busy, std::nullopt);
  EXPECT_EQ(figures.others, std::nullopt);
}

// A call that fails, as for a GPU too old to say, leaves its figure absent.
TEST(NvmlTest, LeavesOutAFigureWhoseCallFails) {
  Driver() = {.memory_result = 3,
              .utilization_result = 3,
              .samples_result = 3,
              .computing = {kUmbra}};
  const base::machine::LiveFigures figures = ReadOnce(&kFakes);

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.slowdown, base::machine::Slowdown::kNone);
  EXPECT_EQ(figures.busy, std::nullopt);
  EXPECT_EQ(figures.others, std::nullopt);
}

}  // namespace
}  // namespace umbra::device::gpu::backend
