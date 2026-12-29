// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app reads its machine's devices and creates those of a render.
// See devices.h.
//
// 1. ReadHardware reads the CPU nodes from sysfs, the files in which Linux
//    describes the hardware. It asks the GPU module, the library with umbra's
//    code for GPUs, to describe the GPUs. A missing module or driver is not a
//    failure: `gpus` then holds the reason. amd64 and arm64 ask alike
//    (docs/adr/0062-gpu-devices-on-both-architectures.md).
// 2. MachineDevicesOf keeps what a choice of devices needs of the hardware:
//    the CPU nodes, and the GPUs that the module calls usable.
// 3. CreateDevices makes a CPU device per chosen node and a GPU device per
//    chosen GPU. It loads the GPU module at the first GPU only.

#include "devices.h"

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/osl/osl.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/device_choice.h"

namespace umbra::devices {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::machine::CpuNode;
using ::umbra::device::gpu::GpuDevice;
using ::umbra::device::gpu::GpuUsability;

// Why no GPU of `hardware` is usable, in a few words.
std::string NoGpuReason(const Hardware& hardware) {
  if (!hardware.gpus.has_value()) {
    return std::string(hardware.gpus.error().message());
  }
  return hardware.gpus->gpus.empty() ? "the machine has none"
                                     : "umbra cannot use those it has";
}

// The GPUs of `hardware` that umbra can use, in the order of their CUDA
// ordinals. None when the hardware describes no GPU.
std::vector<base::identity::CudaOrdinal> UsableGpus(const Hardware& hardware) {
  std::vector<base::identity::CudaOrdinal> usable;
  if (!hardware.gpus.has_value()) {
    return usable;
  }
  for (const GpuDevice& gpu : hardware.gpus->gpus) {
    if (gpu.usability == GpuUsability::kUsable) {
      usable.push_back(gpu.ordinal);
    }
  }
  return usable;
}

// The devices that `hardware` offers to a render: its CPU nodes, its usable
// GPUs, and why it has no usable GPU when it has none.
device::pipeline::MachineDevices MachineDevicesOf(const Hardware& hardware) {
  device::pipeline::MachineDevices machine{
      .cpus = {},
      .gpus = UsableGpus(hardware),
      .no_gpu_reason = NoGpuReason(hardware),
  };
  machine.cpus.reserve(hardware.cpus.size());
  for (const CpuNode& node : hardware.cpus) {
    machine.cpus.push_back(node.node);
  }
  return machine;
}

// The GPUs that the GPU module at its default path describes, or why there
// are none.
std::expected<device::gpu::GpuDevices, Error> ReadGpus() {
  return device::gpu::DefaultModulePath().and_then(device::gpu::DescribeGpus);
}

// The GPU module that `module` holds. Loads the module into `module` when
// it holds none, so a render with only CPU devices never loads it. The
// pointer lives as long as `module`.
std::expected<device::gpu::Module*, Error> LoadOnce(
    std::optional<device::gpu::Module>& module UMBRA_LIFETIMEBOUND) {
  if (module.has_value()) {
    return &*module;
  }
  return device::gpu::DefaultModulePath()
      .and_then(device::gpu::Module::Load)
      .transform([&](device::gpu::Module loaded) {
        return &module.emplace(std::move(loaded));
      });
}

// Creates the device that `device` names: a CPU device on its node, or a
// GPU device made through the GPU module. `module` holds the module once it
// is loaded. Fails with the cause, naming the device, when the module cannot
// be loaded or the GPU cannot be used.
std::expected<std::unique_ptr<device::pipeline::Device>, Error> Create(
    const RenderDevice& device,
    std::optional<device::gpu::Module>& module UMBRA_LIFETIMEBOUND) {
  if (const auto* const node =
          std::get_if<base::identity::NumaNode>(&device.id)) {
    return std::make_unique<device::cpu::CpuDevice>(*node);
  }
  const base::identity::CudaOrdinal ordinal =
      std::get<base::identity::CudaOrdinal>(device.id);
  return LoadOnce(module)
      .and_then([&](device::gpu::Module* loaded) {
        return loaded->CreateDevice(ordinal);
      })
      .transform_error([&](const Error& error) {
        return Error(error.code(), std::format("device {}: {}", device.name,
                                               error.message()));
      });
}

// Adds `device` to the devices of `created`, which owns it. Keeps `devices`
// and `owned` in the same order.
void Own(std::unique_ptr<device::pipeline::Device> device,
         CreatedDevices& created) {
  created.devices.push_back(device.get());
  created.owned.push_back(std::move(device));
}

}  // namespace

std::string DeviceName(base::identity::NumaNode node) {
  return contract::metric::DeviceName(node);
}

std::string DeviceName(base::identity::CudaOrdinal ordinal) {
  return contract::metric::DeviceName(ordinal);
}

std::expected<Hardware, Error> ReadHardware() {
  return ReadHardwareFor(DeviceKind::kGpu);
}

std::expected<Hardware, Error> ReadHardwareFor(DeviceKind kind) {
  auto cpus = base::machine::ReadCpuNodes();
  if (!cpus.has_value()) {
    return std::unexpected(cpus.error());
  }
  return Hardware{
      .cpus = *std::move(cpus),
      .gpus = kind == DeviceKind::kGpu
                  ? ReadGpus()
                  : std::unexpected(Error(ErrorCode::kUnavailable,
                                          "a render on CPUs looks for none")),
      .cpu_isa = base::machine::CpuVectorIsa(),
      .embree_isa = base::bridge::embree::NativeIsa(),
      .osl_batch_width = base::bridge::osl::BatchWidth(),
  };
}

std::vector<RenderDevice> RenderDevices(const Hardware& hardware) {
  return device::pipeline::RenderDevices(MachineDevicesOf(hardware));
}

std::expected<std::vector<RenderDevice>, Error> ResolveDevices(
    const DeviceChoice& choice, const Hardware& hardware) {
  return device::pipeline::ResolveDevices(choice, MachineDevicesOf(hardware));
}

std::expected<CreatedDevices, Error> CreateDevices(
    std::span<const RenderDevice> chosen) {
  CreatedDevices created;
  for (const RenderDevice& device : chosen) {
    auto made = Create(device, created.module);
    if (!made.has_value()) {
      return std::unexpected(made.error());
    }
    Own(*std::move(made), created);
  }
  return created;
}

}  // namespace umbra::devices
