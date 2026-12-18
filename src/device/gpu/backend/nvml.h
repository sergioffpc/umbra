// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The GPU's live figures, read from NVML, the NVIDIA Management Library
// that the driver installs as libnvidia-ml.so.1
// (include/umbra/core/live_devices.h):
//
// - the VRAM in use and the VRAM there is (nvmlDeviceGetMemoryInfo);
// - why the GPU's clocks are slowed down, from the reasons NVML gives
//   (nvmlDeviceGetCurrentClocksEventReasons): "thermal" for the software or
//   hardware thermal slowdown, "power" for the software power cap or the
//   hardware power brake. Any other reason, an idle GPU's included, is no
//   slowdown.
//
// The module loads NVML with dlopen, so that it runs where NVML is missing,
// without these figures. It declares the few NVML types it uses, so that it
// builds without NVML's header. A GPU is found by its PCI address.
//
// The calls go through a table of function pointers, so that a test gives
// fakes of them. This file needs no CUDA, so the device tests build it.

#pragma once

#include <cstdint>
#include <string_view>

#include "umbra/core/live_devices.h"
#include "umbra/core/safety.h"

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

// NVML_SUCCESS: what an NVML call returns when it worked.
inline constexpr int kNvmlSuccess = 0;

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
  // NOLINTNEXTLINE(google-runtime-int): NVML's type.
  int (*UMBRA_NULLABLE clock_reasons)(NvmlGpu* UMBRA_NULLABLE gpu,
                                      unsigned long long* reasons);
};

// The slowdown that the clock event reasons `reasons` say. Thermal wins
// when both a thermal and a power reason hold.
[[nodiscard]] core::Slowdown SlowdownOf(std::uint64_t reasons);

// The live figures of the GPU at PCI address `bus_id` ("0000:01:00.0"),
// through `calls`. Without calls, as when NVML is missing, or for a GPU
// NVML does not find, no figure is read. A call that fails leaves its
// figure absent. The time waited is no figure of NVML's.
[[nodiscard]] core::LiveFigures ReadLiveFigures(
    const NvmlCalls* UMBRA_NULLABLE calls, std::string_view bus_id);

// NVML's calls, once NVML is loaded and initialized, or null when it
// cannot be. The first call loads it. NVML stays loaded until the process
// ends.
[[nodiscard]] const NvmlCalls* UMBRA_NULLABLE LoadedNvml();

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
