// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the GPU module turns NVML's answers into a GPU's live figures
// (src/device/gpu/backend/nvml.h). Fakes of NVML's calls stand for the
// driver:
// - the VRAM in use and in all, as NVML gives them;
// - each clock event reason, as thermal, power or no slowdown;
// - every figure absent without NVML, for a GPU NVML does not find, and
//   for a call that fails.

#include "nvml.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>

#include "umbra/core/live_devices.h"
#include "umbra/core/quantity.h"

namespace umbra::device::gpu::backend {
namespace {

// The PCI address of the one GPU the fakes know.
constexpr const char* kBusId = "0000:01:00.0";

// What the fakes answer.
struct FakeDriver {
  int memory_result = kNvmlSuccess;
  int reasons_result = kNvmlSuccess;
  std::uint64_t reasons = 0;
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

int FindGpu(const char* bus_id, NvmlHandle* handle) {
  if (std::string(bus_id) != kBusId) {
    return 1;
  }
  handle->gpu = TheGpu();
  return kNvmlSuccess;
}

int Memory(NvmlGpu* /*gpu*/, NvmlMemory* memory) {
  memory->total = 16'000;
  memory->used = 4'000;
  memory->free = 12'000;
  return Driver().memory_result;
}

// NOLINTNEXTLINE(google-runtime-int): NVML's type.
int Reasons(NvmlGpu* /*gpu*/, unsigned long long* reasons) {
  *reasons = Driver().reasons;
  return Driver().reasons_result;
}

constexpr NvmlCalls kFakes{
    .gpu_by_bus_id = FindGpu,
    .memory = Memory,
    .clock_reasons = Reasons,
};

TEST(NvmlTest, ReadsTheVramInUseAndInAll) {
  Driver() = {};
  const core::LiveFigures figures = ReadLiveFigures(&kFakes, kBusId);

  EXPECT_EQ(figures.memory_used, core::Bytes(4'000));
  EXPECT_EQ(figures.memory_total, core::Bytes(16'000));
  EXPECT_EQ(figures.slowdown, core::Slowdown::kNone);
}

// The thermal reasons are thermal, the power cap and the power brake are
// power, and the rest, the GPU idle among them, are no slowdown.
TEST(NvmlTest, NamesEachReasonThermalPowerOrNone) {
  EXPECT_EQ(SlowdownOf(kSoftwareThermal), core::Slowdown::kThermal);
  EXPECT_EQ(SlowdownOf(kHardwareThermal), core::Slowdown::kThermal);
  EXPECT_EQ(SlowdownOf(kSoftwarePowerCap), core::Slowdown::kPower);
  EXPECT_EQ(SlowdownOf(kHardwarePowerBrake), core::Slowdown::kPower);
  EXPECT_EQ(SlowdownOf(kHardwareThermal | kSoftwarePowerCap),
            core::Slowdown::kThermal);
  // GPU idle, then the hardware slowdown NVML does not explain.
  EXPECT_EQ(SlowdownOf(0x1), core::Slowdown::kNone);
  EXPECT_EQ(SlowdownOf(0x8), core::Slowdown::kNone);
  EXPECT_EQ(SlowdownOf(0), core::Slowdown::kNone);
}

TEST(NvmlTest, ReadsTheSlowdownOfTheReasons) {
  Driver() = {.memory_result = kNvmlSuccess,
              .reasons_result = kNvmlSuccess,
              .reasons = kSoftwarePowerCap};
  const core::LiveFigures figures = ReadLiveFigures(&kFakes, kBusId);

  EXPECT_EQ(figures.slowdown, core::Slowdown::kPower);
}

TEST(NvmlTest, ReadsNothingWithoutNvml) {
  const core::LiveFigures figures = ReadLiveFigures(nullptr, kBusId);

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.memory_total, std::nullopt);
  EXPECT_EQ(figures.slowdown, std::nullopt);
}

TEST(NvmlTest, ReadsNothingOfAGpuNvmlDoesNotFind) {
  Driver() = {};
  const core::LiveFigures figures = ReadLiveFigures(&kFakes, "0000:02:00.0");

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.memory_total, std::nullopt);
  EXPECT_EQ(figures.slowdown, std::nullopt);
}

// A call that fails, as for a GPU too old to say, leaves its figure absent.
TEST(NvmlTest, LeavesOutAFigureWhoseCallFails) {
  Driver() = {.memory_result = 3, .reasons_result = kNvmlSuccess, .reasons = 0};
  const core::LiveFigures figures = ReadLiveFigures(&kFakes, kBusId);

  EXPECT_EQ(figures.memory_used, std::nullopt);
  EXPECT_EQ(figures.slowdown, core::Slowdown::kNone);
}

}  // namespace
}  // namespace umbra::device::gpu::backend
