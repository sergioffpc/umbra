// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Finds the GPUs of a machine, and makes a render device of each. The code that
// runs a GPU is not in the umbra binary. It is in a library of its own, the GPU
// module, libumbra-gpu.so, and this file loads it.
//
// The problem. umbra has to run on machines with NVIDIA GPUs, and on machines
// that have none. The code for a GPU is built on CUDA and OptiX, NVIDIA's
// libraries. A machine without a GPU has no use for it, and umbra can be
// built without it.
//
// The solution. umbra never links CUDA. As it runs, it looks for the module's
// file, and loads it with dlopen, the call by which a program takes in a
// library while it runs:
//
//   umbra binary ── this loader ──▶ libumbra-gpu.so ──▶ CUDA, OptiX ──▶ GPU
//                        │
//                        └─▶ no such file: umbra has no GPU devices
//
// Then the module says which GPUs the CUDA runtime sees, and which of them
// umbra can render on. include/umbra/device/gpu/module_abi.h explains how the
// two sides talk.
//
// The devices. Each GPU is a device of its own, named gpu<ordinal>, such as
// gpu0. It implements the same interface as a CPU device, so the rest of umbra
// drives both alike (include/umbra/device/pipeline/device.h). It copies
// the scene into the GPU's memory at a commit. It then renders sample passes,
// which it takes from the counter that all devices share
// (include/umbra/contract/pass/image_tile_counter.h). How a GPU traces rays and
// renders is in src/device/gpu/backend/pipeline.h and
// src/device/gpu/backend/paths.h.
//
// A GPU is wired to one of the machine's NUMA nodes, a group of cores with
// memory near them. The loader reads which one from sysfs
// (include/umbra/base/machine/cpu_topology.h).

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
#include "umbra/base/identity/identity.h"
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
  base::identity::CudaOrdinal ordinal{};
  // Whether umbra can render on it, or why not.
  GpuUsability usability = GpuUsability::kUsable;
  // The product name the CUDA runtime gives.
  std::string name;
  // Its compute capability. sm_120 is the oldest the module runs on.
  ComputeCapability capability{};
  // Its total memory.
  base::quantity::Bytes memory_bytes{0};
  // The NUMA node the GPU is attached to, when the machine says.
  std::optional<base::identity::NumaNode> numa_node;
};

// Every GPU the CUDA runtime sees, and what they run on.
struct GpuDevices {
  // In CUDA order, at most kMaxGpus.
  std::vector<GpuDevice> gpus;
  // The kernel driver's version ("615.71"), or empty when unknown.
  std::string driver_version;
  // The CUDA version the driver supports, or 0 when the driver does not
  // say.
  CudaVersion cuda_driver_version{};
  // The OptiX version the module is built against.
  OptixVersion optix_version{};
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
  // product zone by zone, each in steps of 16 passes
  // (src/device/gpu/zone_steps.h). A step runs over the pixels of its zone, in
  // waves of paths (src/device/gpu/backend/paths.h). The device copies its
  // film into host memory once the counter is exhausted. It also copies after
  // a step when a copy request asks (contract::product::CopyRequest). Fails
  // with kUnavailable, and the cause, when the GPU cannot be used.
  [[nodiscard]] std::expected<std::unique_ptr<pipeline::Device>,
                              base::core::Error>
  CreateDevice(base::identity::CudaOrdinal ordinal) const UMBRA_LIFETIMEBOUND;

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
