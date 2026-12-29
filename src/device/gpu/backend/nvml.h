// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a GPU says of itself while it renders: how full it is, how busy, and
// whether something slows it down. The live progress shows these figures
// (include/umbra/base/machine/live_devices.h).
//
// They come from NVML, the NVIDIA Management Library, which the driver installs
// as libnvidia-ml.so.1. It is the library behind the nvidia-smi command. The
// figures, and the NVML call that gives each:
//
// - The VRAM in use, and the VRAM there is (nvmlDeviceGetMemoryInfo). VRAM is
//   the GPU's own memory.
// - Why the GPU's clocks are slowed down
//   (nvmlDeviceGetCurrentClocksEventReasons). A GPU that gets too hot, or draws
//   too much power, runs its clocks slower to protect itself. "thermal" stands
//   for the software or hardware thermal slowdown, and "power" for the software
//   power cap or the hardware power brake. Any other reason, an idle GPU's
//   included, is no slowdown.
// - The share of the time a kernel ran, NVML's utilization.gpu
//   (nvmlDeviceGetUtilizationRates), over NVML's last sample period.
// - The share of the time since the last read that the GPU ran slowed by its
//   power or thermal limit (nvmlDeviceGetViolationStatus). NVML keeps a running
//   total of the time that each limit held the GPU. So two reads give the time
//   in between. Say the power limit's total grew by 0.3 s and the thermal
//   limit's by 0.1 s, within 1 s. The two may have held at once, so they do not
//   add up. The larger one stands for both, and the share is 30%.
// - The share of the last second that other processes than umbra's took
//   (nvmlDeviceGetProcessUtilization): the sum of their mean SM shares. The
//   SMs, the streaming multiprocessors, are the GPU's cores for kernels. NVML
//   names processes by the PIDs of its own namespace. In a container, umbra's
//   PID is another, and is then missing from the GPU's compute processes
//   (nvmlDeviceGetComputeRunningProcesses_v3). NVML cannot tell umbra's work
//   from the others' there, so the share is left out.
//
// The module loads NVML with dlopen, so that it runs where NVML is missing,
// without these figures. It declares the few NVML types it uses, so that it
// builds without NVML's header. A GPU is found by its PCI address, which names
// its slot on the machine's bus.
//
// The calls go through a table of function pointers, so that a test gives fakes
// of them. This file needs no CUDA, so the device tests build it.

#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// NVML's handle of a GPU, which only NVML reads.
struct NvmlGpu;

// Where NVML writes a GPU's handle: nvmlDevice_t*. It holds one pointer, so
// it is laid out as the pointer is.
struct NvmlHandle {
  NvmlGpu* UMBRA_NULLABLE gpu = nullptr;
};

// nvmlMemory_t: a GPU's memory in bytes.
struct NvmlMemory {
  unsigned long long total = 0;  // NOLINT(google-runtime-int): NVML's type.
  unsigned long long free = 0;   // NOLINT(google-runtime-int): NVML's type.
  unsigned long long used = 0;   // NOLINT(google-runtime-int): NVML's type.
};

// nvmlUtilization_t: the shares of NVML's last sample period, in percent.
struct NvmlUtilization {
  // The share of the time a kernel ran.
  unsigned int gpu = 0;
  // The share of the time the memory was read or written.
  unsigned int memory = 0;
};

// nvmlViolationTime_t: when NVML read the counter, in microseconds, and the
// time a limit held the GPU, in nanoseconds.
struct NvmlViolationTime {
  // NOLINTNEXTLINE(google-runtime-int,custom-umbra-unit-time): NVML's type.
  unsigned long long reference_time = 0;
  // NOLINTNEXTLINE(google-runtime-int,custom-umbra-unit-time): NVML's type.
  unsigned long long violation_time = 0;
};

// nvmlProcessUtilizationSample_t: a process's shares of one sample period,
// in percent, stamped in microseconds of the wall clock.
struct NvmlProcessSample {
  // The process, by its PID in NVML's namespace.
  unsigned int pid = 0;
  // When the sample was taken, in microseconds of the wall clock.
  // NOLINTNEXTLINE(google-runtime-int,custom-umbra-unit-time): NVML's type.
  unsigned long long time_stamp = 0;
  // The percent of the period the process ran kernels on the SMs.
  unsigned int sm = 0;
  // The percent of the period it read or wrote the memory.
  unsigned int memory = 0;
  // The percent of the period it used the video encoder and decoder.
  unsigned int encoder = 0;
  unsigned int decoder = 0;
};

// nvmlProcessInfo_t: a process that holds a context on the GPU.
struct NvmlProcessInfo {
  // The process, by its PID in NVML's namespace.
  unsigned int pid = 0;
  // The bytes of VRAM it holds.
  // NOLINTNEXTLINE(google-runtime-int): NVML's type.
  unsigned long long used_gpu_memory = 0;
  // The MIG instances it runs in, on a GPU split by MIG.
  unsigned int gpu_instance_id = 0;
  unsigned int compute_instance_id = 0;
};

// NVML_SUCCESS: what an NVML call returns when it worked.
inline constexpr int kNvmlSuccess = 0;
// NVML_ERROR_NOT_FOUND: no sample is newer than the time asked.
inline constexpr int kNvmlNotFound = 6;
// NVML_ERROR_INSUFFICIENT_SIZE: the buffer given is too small, and the
// count says how many entries there are.
inline constexpr int kNvmlInsufficientSize = 7;

// The limits whose time nvmlDeviceGetViolationStatus counts, of
// nvmlPerfPolicyType_t.
inline constexpr int kPowerPolicy = 0;
inline constexpr int kThermalPolicy = 1;

// The bits of the clock event reasons (nvmlClocksEventReason*) that slow
// the clocks down.
inline constexpr std::uint64_t kSoftwarePowerCap = 0x4;
inline constexpr std::uint64_t kSoftwareThermal = 0x20;
inline constexpr std::uint64_t kHardwareThermal = 0x40;
inline constexpr std::uint64_t kHardwarePowerBrake = 0x80;

// The NVML calls the module makes, with NVML's signatures. A call NVML
// lacks is null, and its figure stays absent.
struct NvmlCalls {
  // nvmlDeviceGetHandleByPciBusId_v2.
  int (*UMBRA_NULLABLE gpu_by_bus_id)(const char* bus_id, NvmlHandle* handle);
  // nvmlDeviceGetMemoryInfo.
  int (*UMBRA_NULLABLE memory)(NvmlGpu* UMBRA_NULLABLE gpu, NvmlMemory* memory);
  // nvmlDeviceGetCurrentClocksEventReasons, or the older
  // nvmlDeviceGetCurrentClocksThrottleReasons.
  int (*UMBRA_NULLABLE clock_reasons)(
      NvmlGpu* UMBRA_NULLABLE gpu,
      unsigned long long* reasons);  // NOLINT(google-runtime-int): NVML's.
  // nvmlDeviceGetUtilizationRates.
  int (*UMBRA_NULLABLE utilization)(NvmlGpu* UMBRA_NULLABLE gpu,
                                    NvmlUtilization* utilization);
  // nvmlDeviceGetViolationStatus, for one of the policies above.
  int (*UMBRA_NULLABLE violation)(NvmlGpu* UMBRA_NULLABLE gpu, int policy,
                                  NvmlViolationTime* time);
  // nvmlDeviceGetProcessUtilization: the samples newer than `last_seen`,
  // in microseconds of the wall clock. A null `samples` asks for the count.
  int (*UMBRA_NULLABLE process_utilization)(
      NvmlGpu* UMBRA_NULLABLE gpu, NvmlProcessSample* UMBRA_NULLABLE samples,
      unsigned int* count,
      unsigned long long last_seen);  // NOLINT(google-runtime-int): NVML's.
  // nvmlDeviceGetComputeRunningProcesses_v3. A null `processes` asks for
  // the count.
  int (*UMBRA_NULLABLE compute_processes)(
      NvmlGpu* UMBRA_NULLABLE gpu, unsigned int* count,
      NvmlProcessInfo* UMBRA_NULLABLE processes);
};

// The slowdown that the clock event reasons `reasons` say. Thermal wins
// when both a thermal and a power reason hold.
[[nodiscard]] base::machine::Slowdown SlowdownOf(std::uint64_t reasons);

// When a read of a GPU's figures happens.
struct NvmlReadTime {
  // On the steady clock, which spans two reads.
  std::chrono::steady_clock::time_point steady;
  // On the wall clock, which stamps NVML's samples.
  std::chrono::system_clock::time_point wall;
};

// Reads the live figures of one GPU for umbra's process. The throttled
// share spans two reads, so the meter keeps what the last read counted.
// Any thread reads at any time.
class NvmlMeter {
 public:
  // A meter whose GPU umbra's process `pid` renders on.
  explicit NvmlMeter(unsigned int pid) : pid_(pid) {}

  // The live figures of the GPU at PCI address `bus_id` ("0000:01:00.0"),
  // through `calls`, at `now`. Without calls, as when NVML is missing, or
  // for a GPU NVML does not find, no figure is read. A call that fails
  // leaves its figure absent. The first read leaves the throttled share
  // absent too. The time waited is no figure of NVML's.
  [[nodiscard]] base::machine::LiveFigures Read(
      const NvmlCalls* UMBRA_NULLABLE calls, std::string_view bus_id,
      const NvmlReadTime& now) const;

 private:
  // The time each limit held the GPU, at one read.
  struct Violations {
    // When they were read.
    std::chrono::steady_clock::time_point time;
    // The time held by the power limit, then by the thermal limit, each
    // none when NVML did not say.
    std::optional<std::chrono::nanoseconds> power;
    std::optional<std::chrono::nanoseconds> thermal;
  };

  // The share of the time since the last read that a limit held `gpu`.
  // Keeps this read for the next.
  [[nodiscard]] std::optional<base::quantity::Fraction> ThrottledShare(
      const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu,
      std::chrono::steady_clock::time_point now) const;

  // umbra's process.
  unsigned int pid_;
  // Guards `last_`, which each read replaces.
  mutable std::mutex mutex_;
  // What the last read counted, or none before the first.
  mutable std::optional<Violations> last_ UMBRA_GUARDED_BY(mutex_);
};

// NVML's calls, once NVML is loaded and initialized, or null when it
// cannot be. The first call loads it. NVML stays loaded until the process
// ends.
[[nodiscard]] const NvmlCalls* UMBRA_NULLABLE LoadedNvml();

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
