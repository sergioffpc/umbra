// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Loads the GPU module, libumbra-gpu.so, at run time. umbra never links CUDA:
// the GPU backend lives in that module, which is loaded only when it is
// installed, and which describes the GPUs the CUDA runtime sees.
//
// A GPU is a device of its own, gpu<ordinal>, which commits into the GPU's
// memory and renders the sample passes it takes from the counter every
// device shares; see include/umbra/device/device.h for devices and frames,
// include/umbra/device/pass_counter.h for sample passes, and
// src/device/gpu/backend/pipeline.h for how a GPU traces rays with
// OptiX. Each GPU is attached to a NUMA node, which the loader reads from
// sysfs; see include/umbra/core/cpu_topology.h.

#ifndef UMBRA_DEVICE_GPU_MODULE_H_
#define UMBRA_DEVICE_GPU_MODULE_H_

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module_abi.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// The file name of the GPU module.
inline constexpr std::string_view kModuleFileName = "libumbra-gpu.so";

// Where umbra looks for the GPU module: lib/libumbra-gpu.so next to the bin/
// directory of the running executable, in the build tree as when installed.
// Fails with kUnavailable when /proc/self/exe cannot be read.
[[nodiscard]] std::expected<std::filesystem::path, core::Error>
DefaultModulePath();

// One GPU, usable or not.
struct GpuDevice {
  // The CUDA ordinal: gpu<ordinal> as a render device.
  int ordinal = 0;
  // Whether umbra can render on it, or why not.
  GpuUsability usability = GpuUsability::kUsable;
  // The product name the CUDA runtime gives.
  std::string name;
  // Its compute capability, sm_<major><minor>: 12 and 0 for sm_120, the
  // oldest the module runs on.
  int sm_major = 0;
  int sm_minor = 0;
  // Its total memory, in bytes.
  std::uint64_t memory_bytes = 0;
  // The NUMA node the GPU is attached to, when the machine says.
  std::optional<int> numa_node;
};

// Every GPU the CUDA runtime sees, and what they run on.
struct GpuDevices {
  // In CUDA order, at most kMaxGpus.
  std::vector<GpuDevice> gpus;
  // The kernel driver's version ("615.71"), or empty when unknown.
  std::string driver_version;
  // The CUDA version the driver supports, as cudaDriverGetVersion gives
  // it: 13040 for CUDA 13.4.
  int cuda_driver_version = 0;
  // The OptiX version the module is built against: 90100 for OptiX 9.1.0.
  int optix_version = 0;
  // Why OptiX cannot be used, for GPUs that are kNoOptix.
  std::string optix_error;
};

// A loaded GPU module. Unloads it when destroyed, so every device it created
// must be destroyed first. Moving it moves the loaded module.
class UMBRA_OWNER Module {
 public:
  // Loads the module at `path`. Fails with kNotFound when there is no file,
  // and with kUnavailable when it is not a GPU module of this build.
  [[nodiscard]] static std::expected<Module, core::Error> Load(
      const std::filesystem::path& path);

  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  Module(Module&& other) noexcept;
  Module& operator=(Module&& other) noexcept;
  ~Module();

  // Every GPU, usable or not, with the driver's version, read from sysfs,
  // and each GPU's NUMA node, from its PCI address in sysfs. Fails with
  // kUnavailable when the CUDA runtime cannot be initialized.
  [[nodiscard]] std::expected<GpuDevices, core::Error> DescribeDevices() const;

  // A device on the usable GPU of CUDA ordinal `ordinal`, named
  // gpu<ordinal>, which commits into the GPU's memory and renders through
  // the module: the module must stay loaded while it lives. It renders a
  // product in batches of kPassesPerLaunch sample passes, one launch each
  // over the whole data window, and copies its film into host memory once
  // the counter is exhausted, and after a batch when a copy request asks
  // (device::CopyRequest). Fails with kUnavailable, and the cause, when the
  // GPU cannot be used.
  [[nodiscard]] std::expected<std::unique_ptr<device::Device>, core::Error>
  CreateDevice(int ordinal) const UMBRA_LIFETIMEBOUND;

 private:
  // A module dlopen gave as `handle`, whose entry point returned `api`, of
  // this build's ABI version.
  Module(void* handle, const ModuleApi& api);

  // dlopen's handle; null once moved from.
  void* UMBRA_NULLABLE handle_;
  // The module's table, in the module's memory, valid while it is loaded;
  // null once moved from.
  const ModuleApi* UMBRA_NULLABLE api_;
};

// The GPUs of the module at `path`, which it loads for the call and
// unloads: what `umbra devices` lists. Fails, with the reason, when the
// module is missing or the CUDA runtime cannot be initialized.
[[nodiscard]] std::expected<GpuDevices, core::Error> DescribeGpus(
    const std::filesystem::path& path);

}  // namespace umbra::device::gpu

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_MODULE_H_
