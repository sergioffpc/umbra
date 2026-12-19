// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Loads the GPU module, libumbra-gpu.so, at run time. umbra never links CUDA.
// The GPU backend lives in that module, which umbra loads only when it is
// installed. The module describes the GPUs the CUDA runtime sees.
//
// Each GPU is a device of its own, gpu<ordinal>. The device commits into the
// GPU's memory. It renders the sample passes it takes from the counter that
// every device shares. Pointers:
// - include/umbra/device/pipeline/device.h: devices and frames;
// - include/umbra/contract/pass/pass_counter.h: sample passes;
// - src/device/gpu/backend/pipeline.h: how a GPU traces rays with OptiX.
//
// Each GPU is attached to a NUMA node, which the loader reads from sysfs.
// See include/umbra/base/machine/cpu_topology.h.

#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/identity.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu {

// The file name of the GPU module.
inline constexpr std::string_view kModuleFileName = "libumbra-gpu.so";

// Where umbra looks for the GPU module: lib/libumbra-gpu.so next to the bin/
// directory of the running executable. The path is the same in the build
// tree and when installed. Fails with kUnavailable when /proc/self/exe cannot
// be read.
[[nodiscard]] std::expected<std::filesystem::path, base::core::Error>
DefaultModulePath();

// One GPU, usable or not.
struct GpuDevice {
  // The CUDA ordinal: gpu<ordinal> as a render device.
  base::quantity::CudaOrdinal ordinal{};
  // Whether umbra can render on it, or why not.
  GpuUsability usability = GpuUsability::kUsable;
  // The product name the CUDA runtime gives.
  std::string name;
  // Its compute capability, sm_<major><minor>: 12 and 0 for sm_120, the
  // oldest the module runs on.
  int sm_major = 0;
  int sm_minor = 0;
  // Its total memory.
  base::quantity::Bytes memory_bytes{0};
  // The NUMA node the GPU is attached to, when the machine says.
  std::optional<base::quantity::NumaNode> numa_node;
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

// A loaded GPU module. It unloads the module when destroyed, so every device
// it created must be destroyed first. Moving it moves the loaded module.
class UMBRA_OWNER Module {
 public:
  // Loads the module at `path`. Fails with kNotFound when there is no file,
  // and with kUnavailable when it is not a GPU module of this build.
  [[nodiscard]] static std::expected<Module, base::core::Error> Load(
      const std::filesystem::path& path);

  Module(const Module&) = delete;
  Module& operator=(const Module&) = delete;
  Module(Module&& other) noexcept;
  Module& operator=(Module&& other) noexcept;
  ~Module();

  // Every GPU, usable or not, with the driver's version, read from sysfs.
  // Each GPU's NUMA node comes from its PCI address in sysfs. Fails with
  // kUnavailable when the CUDA runtime cannot be initialized.
  [[nodiscard]] std::expected<GpuDevices, base::core::Error> DescribeDevices()
      const;

  // A device on the usable GPU of CUDA ordinal `ordinal`, named gpu<ordinal>.
  // The device commits into the GPU's memory and renders through the module.
  // The module must stay loaded while the device lives. The device renders a
  // product in batches of about contract::pass::kBatchTarget passes. Each batch
  // is one launch over the whole data window. The device copies its film into
  // host memory once the counter is exhausted. It also copies after a batch
  // when a copy request asks (contract::product::CopyRequest). Fails with
  // kUnavailable, and the cause, when the GPU cannot be used.
  [[nodiscard]] std::expected<std::unique_ptr<pipeline::Device>,
                              base::core::Error>
  CreateDevice(base::quantity::CudaOrdinal ordinal) const UMBRA_LIFETIMEBOUND;

 private:
  // A module that dlopen gave as `handle`. Its entry point returned `api`,
  // of this build's ABI version.
  Module(void* handle, const ModuleApi& api);

  // dlopen's handle. Null once moved from.
  void* UMBRA_NULLABLE handle_;
  // The module's table, in the module's memory, valid while the module is
  // loaded. Null once moved from.
  const ModuleApi* UMBRA_NULLABLE api_;
};

// The GPUs of the module at `path`: what `umbra devices` lists. It loads the
// module for the call and unloads it after. Fails, with the reason, when the
// module is missing or the CUDA runtime cannot be initialized.
[[nodiscard]] std::expected<GpuDevices, base::core::Error> DescribeGpus(
    const std::filesystem::path& path);

}  // namespace umbra::device::gpu

UMBRA_ASSUME_NONNULL_END
