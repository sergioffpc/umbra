// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The NVML figures of src/device/gpu/backend/nvml.h. LoadedNvml dlopens
// libnvidia-ml.so.1, finds the calls, and initializes NVML, once. Any
// failure leaves NVML unloaded, and every figure absent.

#include "nvml.h"

#include <dlfcn.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/core/live_devices.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"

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

}  // namespace

core::Slowdown SlowdownOf(std::uint64_t reasons) {
  if ((reasons & (kSoftwareThermal | kHardwareThermal)) != 0) {
    return core::Slowdown::kThermal;
  }
  if ((reasons & (kSoftwarePowerCap | kHardwarePowerBrake)) != 0) {
    return core::Slowdown::kPower;
  }
  return core::Slowdown::kNone;
}

core::LiveFigures ReadLiveFigures(const NvmlCalls* UMBRA_NULLABLE calls,
                                  std::string_view bus_id) {
  core::LiveFigures figures;
  NvmlHandle handle;
  if (calls == nullptr || calls->gpu_by_bus_id == nullptr ||
      calls->gpu_by_bus_id(std::string(bus_id).c_str(), &handle) !=
          kNvmlSuccess ||
      handle.gpu == nullptr) {
    return figures;
  }
  NvmlGpu* UMBRA_NULLABLE const gpu = handle.gpu;
  if (NvmlMemory memory;
      calls->memory != nullptr && calls->memory(gpu, &memory) == kNvmlSuccess) {
    figures.memory_used = core::Bytes(memory.used);
    figures.memory_total = core::Bytes(memory.total);
  }
  // NOLINTNEXTLINE(google-runtime-int): NVML's type.
  if (unsigned long long reasons = 0;
      calls->clock_reasons != nullptr &&
      calls->clock_reasons(gpu, &reasons) == kNvmlSuccess) {
    figures.slowdown = SlowdownOf(reasons);
  }
  return figures;
}

const NvmlCalls* UMBRA_NULLABLE LoadedNvml() {
  static const std::optional<NvmlCalls> kCalls = LoadNvml();
  return kCalls.has_value() ? &*kCalls : nullptr;
}

}  // namespace umbra::device::gpu::backend
