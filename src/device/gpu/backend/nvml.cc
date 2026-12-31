// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The NVML figures of src/device/gpu/backend/nvml.h. LoadedNvml dlopens
// libnvidia-ml.so.1, finds the calls, and initializes NVML, once. Any failure
// leaves NVML unloaded, and every figure absent.
//
// A read of the share that other processes took:
// 1. Lists the GPU's compute processes. Without umbra's PID among them, NVML
//    cannot tell the processes apart, and the share is left out.
// 2. Takes the process samples of the last second. NVML_ERROR_NOT_FOUND means
//    that no process ran a kernel, so the share is 0.
// 3. Averages each process's SM shares, and sums the means of the processes
//    other than umbra's, capped at 100%. Say one process has samples of 10% and
//    20%, and another has one of 5%. Their means are 15% and 5%, and the share
//    is 20%.

#include "nvml.h"

#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::device::gpu::backend {
namespace {

// The symbol `name` of `library` as a function of type `Function`, or null.
template <typename Function>
Function UMBRA_NULLABLE Symbol(void* library, const char* name) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dlsym.
  return reinterpret_cast<Function>(dlsym(library, name));
}

// Loads NVML and initializes it. Gives its calls, or none when it cannot.
std::optional<NvmlCalls> LoadNvml() {
  void* const library = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
  if (library == nullptr) {
    return std::nullopt;
  }
  using Init = int (*)();
  const auto init = Symbol<Init>(library, "nvmlInit_v2");
  NvmlCalls calls{
      .gpu_by_bus_id = Symbol<decltype(NvmlCalls::gpu_by_bus_id)>(
          library, "nvmlDeviceGetHandleByPciBusId_v2"),
      .memory = Symbol<decltype(NvmlCalls::memory)>(library,
                                                    "nvmlDeviceGetMemoryInfo"),
      .clock_reasons = Symbol<decltype(NvmlCalls::clock_reasons)>(
          library, "nvmlDeviceGetCurrentClocksEventReasons"),
      .utilization = Symbol<decltype(NvmlCalls::utilization)>(
          library, "nvmlDeviceGetUtilizationRates"),
      .violation = Symbol<decltype(NvmlCalls::violation)>(
          library, "nvmlDeviceGetViolationStatus"),
      .process_utilization = Symbol<decltype(NvmlCalls::process_utilization)>(
          library, "nvmlDeviceGetProcessUtilization"),
      .compute_processes = Symbol<decltype(NvmlCalls::compute_processes)>(
          library, "nvmlDeviceGetComputeRunningProcesses_v3"),
  };
  if (calls.clock_reasons == nullptr) {
    calls.clock_reasons = Symbol<decltype(NvmlCalls::clock_reasons)>(
        library, "nvmlDeviceGetCurrentClocksThrottleReasons");
  }
  if (init == nullptr || calls.gpu_by_bus_id == nullptr ||
      init() != kNvmlSuccess) {
    dlclose(library);
    return std::nullopt;
  }
  return calls;
}

// The span of the shares of other processes: the last second.
constexpr std::chrono::seconds kOthersWindow{1};

// The handle of the GPU at `bus_id`, or null when NVML does not find it.
NvmlGpu* UMBRA_NULLABLE FindGpu(const NvmlCalls& calls,
                                std::string_view bus_id) {
  NvmlHandle handle;
  if (calls.gpu_by_bus_id == nullptr ||
      calls.gpu_by_bus_id(std::string(bus_id).c_str(), &handle) !=
          kNvmlSuccess) {
    return nullptr;
  }
  return handle.gpu;
}

// Reads the VRAM in use and in all, and the slowdown, into `figures`.
void ReadMemoryAndSlowdown(const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu,
                           base::machine::LiveFigures& figures) {
  if (NvmlMemory memory;
      calls.memory != nullptr && calls.memory(gpu, &memory) == kNvmlSuccess) {
    figures.memory_used = base::quantity::Bytes(memory.used);
    figures.memory_total = base::quantity::Bytes(memory.total);
  }
  // NOLINTNEXTLINE(google-runtime-int): NVML's type.
  if (unsigned long long reasons = 0;
      calls.clock_reasons != nullptr &&
      calls.clock_reasons(gpu, &reasons) == kNvmlSuccess) {
    figures.slowdown = SlowdownOf(reasons);
  }
}

// The share of the time a kernel ran, or none. NVML gives it in percent.
std::optional<base::quantity::Fraction> BusyShare(const NvmlCalls& calls,
                                                  NvmlGpu* UMBRA_NULLABLE gpu) {
  NvmlUtilization utilization;
  if (calls.utilization == nullptr ||
      calls.utilization(gpu, &utilization) != kNvmlSuccess) {
    return std::nullopt;
  }
  return base::quantity::FromHundredths(utilization.gpu);
}

// The time the limit `policy` held `gpu`, or none.
std::optional<std::chrono::nanoseconds> ViolationTime(
    const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu, int policy) {
  NvmlViolationTime time;
  if (calls.violation == nullptr ||
      calls.violation(gpu, policy, &time) != kNvmlSuccess) {
    return std::nullopt;
  }
  return std::chrono::nanoseconds(time.violation_time);
}

// The growth of a time from `before` to `now`, or none when either lacks
// it. A time that fell grew by nothing.
std::optional<std::chrono::nanoseconds> Growth(
    std::optional<std::chrono::nanoseconds> before,
    std::optional<std::chrono::nanoseconds> now) {
  if (!before.has_value() || !now.has_value()) {
    return std::nullopt;
  }
  return std::max(*now - *before, std::chrono::nanoseconds(0));
}

// Whether `pid` is among the compute processes of `gpu`.
bool IsComputing(const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu,
                 unsigned int pid) {
  if (calls.compute_processes == nullptr) {
    return false;
  }
  unsigned int count = 0;
  if (const int counted = calls.compute_processes(gpu, &count, nullptr);
      counted != kNvmlSuccess && counted != kNvmlInsufficientSize) {
    return false;
  }
  std::vector<NvmlProcessInfo> processes(count);
  if (count > 0 &&
      calls.compute_processes(gpu, &count, processes.data()) != kNvmlSuccess) {
    return false;
  }
  processes.resize(std::min<std::size_t>(count, processes.size()));
  return std::ranges::any_of(processes, [pid](const NvmlProcessInfo& process) {
    return process.pid == pid;
  });
}

// The process samples of `gpu` newer than `since`, in microseconds of the
// wall clock: empty when no process ran, none when NVML cannot say.
std::optional<std::vector<NvmlProcessSample>> ProcessSamples(
    const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu,
    // NOLINTNEXTLINE(google-runtime-int): NVML's type.
    unsigned long long since) {
  unsigned int count = 0;
  const int counted = calls.process_utilization(gpu, nullptr, &count, since);
  if (counted == kNvmlNotFound || (counted == kNvmlSuccess && count == 0)) {
    return std::vector<NvmlProcessSample>();
  }
  if (counted != kNvmlInsufficientSize && counted != kNvmlSuccess) {
    return std::nullopt;
  }
  std::vector<NvmlProcessSample> samples(count);
  const int read =
      calls.process_utilization(gpu, samples.data(), &count, since);
  if (read == kNvmlNotFound) {
    return std::vector<NvmlProcessSample>();
  }
  if (read != kNvmlSuccess) {
    return std::nullopt;
  }
  samples.resize(std::min<std::size_t>(count, samples.size()));
  return samples;
}

// The share of the last second before `now` that processes other than
// `pid` took of `gpu`. None when NVML cannot tell the processes apart, or
// cannot say. NVML gives each sample's share in percent.
std::optional<base::quantity::Fraction> OthersShare(
    const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu, unsigned int pid,
    std::chrono::system_clock::time_point now) {
  if (calls.process_utilization == nullptr || !IsComputing(calls, gpu, pid)) {
    return std::nullopt;
  }
  const auto since = std::chrono::duration_cast<std::chrono::microseconds>(
      (now - kOthersWindow).time_since_epoch());
  const auto samples = ProcessSamples(
      calls, gpu,
      static_cast<unsigned long long>(  // NOLINT(google-runtime-int): NVML's.
          std::max<std::int64_t>(since.count(), 0)));
  if (!samples.has_value()) {
    return std::nullopt;
  }
  // Each process's sum of SM shares, and its count of samples.
  std::map<unsigned int, std::pair<double, int>> processes;
  for (const NvmlProcessSample& sample : *samples) {
    auto& [sum, count] = processes[sample.pid];
    sum += static_cast<double>(sample.sm);
    ++count;
  }
  double others = 0.0;
  for (const auto& [process, shares] : processes) {
    if (process != pid) {
      others += shares.first / static_cast<double>(shares.second);
    }
  }
  return base::quantity::ShareOf(
      others, static_cast<double>(base::quantity::kHundredths));
}

}  // namespace

base::machine::Slowdown SlowdownOf(std::uint64_t reasons) {
  if ((reasons & (kSoftwareThermal | kHardwareThermal)) != 0) {
    return base::machine::Slowdown::kThermal;
  }
  if ((reasons & (kSoftwarePowerCap | kHardwarePowerBrake)) != 0) {
    return base::machine::Slowdown::kPower;
  }
  return base::machine::Slowdown::kNone;
}

base::machine::LiveFigures NvmlMeter::Read(
    const NvmlCalls* UMBRA_NULLABLE calls, std::string_view bus_id,
    const NvmlReadTime& now) const {
  base::machine::LiveFigures figures;
  if (calls == nullptr) {
    return figures;
  }
  NvmlGpu* UMBRA_NULLABLE const gpu = FindGpu(*calls, bus_id);
  if (gpu == nullptr) {
    return figures;
  }
  ReadMemoryAndSlowdown(*calls, gpu, figures);
  figures.busy = BusyShare(*calls, gpu);
  figures.throttled = ThrottledShare(*calls, gpu, now.steady);
  figures.others = OthersShare(*calls, gpu, pid_, now.wall);
  return figures;
}

std::optional<base::quantity::Fraction> NvmlMeter::ThrottledShare(
    const NvmlCalls& calls, NvmlGpu* UMBRA_NULLABLE gpu,
    std::chrono::steady_clock::time_point now) const {
  const Violations read{
      .time = now,
      .power = ViolationTime(calls, gpu, kPowerPolicy),
      .thermal = ViolationTime(calls, gpu, kThermalPolicy),
  };
  const std::scoped_lock lock(mutex_);
  const std::optional<Violations> last = std::exchange(last_, read);
  if (!last.has_value() || now <= last->time) {
    return std::nullopt;
  }
  const auto power = Growth(last->power, read.power);
  const auto thermal = Growth(last->thermal, read.thermal);
  if (!power.has_value() && !thermal.has_value()) {
    return std::nullopt;
  }
  const std::chrono::duration<double> held =
      std::max(power.value_or(std::chrono::nanoseconds(0)),
               thermal.value_or(std::chrono::nanoseconds(0)));
  const std::chrono::duration<double> span = now - last->time;
  return base::quantity::ShareOf(held.count(), span.count());
}

const NvmlCalls* UMBRA_NULLABLE LoadedNvml() {
  static const std::optional<NvmlCalls> kCalls = LoadNvml();
  return kCalls.has_value() ? &*kCalls : nullptr;
}

}  // namespace umbra::device::gpu::backend
