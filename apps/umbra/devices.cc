// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app finds and creates its render devices. See devices.h.
//
// 1. ReadHardware reads the CPU nodes from sysfs. It asks the GPU module,
//    from its default path, to describe the GPUs. A missing module or driver
//    leaves the GPUs as the error, and is not a failure. amd64 and arm64 ask
//    alike (docs/adr/0062-gpu-devices-on-both-architectures.md).
// 2. RenderDevices names a device for every CPU node. Then it names one for
//    every GPU that the module calls usable, in CUDA ordinal order.
// 3. ResolveDevices takes "all", or no value, for every device a render may
//    use. It takes "none" for no device. Otherwise it splits --devices at
//    commas, and looks each name up in the order given. It rejects empty,
//    unknown and repeated names. It rejects the GPUs too, which compute no
//    light (CanRender).
// 4. CreateDevices makes a CPU device per chosen node and a GPU device per
//    chosen GPU. It loads the GPU module at the first GPU only.

#include "devices.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/osl/osl.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::devices {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::machine::CpuNode;
using ::umbra::device::gpu::GpuDevice;
using ::umbra::device::gpu::GpuUsability;

// The error of a --devices value that names no device, a device twice, or a
// device that cannot render. Its code, kInvalidArgument, makes it a usage
// error.
Error DeviceError(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// Whether `spec`, a --devices value, asks for every device a render may use.
bool IsEveryDevice(std::string_view spec) {
  return spec.empty() || spec == "all";
}

// The device of `devices` named `name`. Fails when there is none, or when a
// render may not use the device.
std::expected<RenderDevice, Error> FindDevice(
    std::string_view name, std::span<const RenderDevice> devices) {
  const auto found = std::ranges::find(devices, name, &RenderDevice::name);
  if (found == devices.end()) {
    return std::unexpected(DeviceError(std::format(
        "unknown device '{}'; run umbra devices to list them", name)));
  }
  if (!CanRender(found->kind())) {
    return std::unexpected(DeviceError(std::format(
        "device '{}' cannot render: GPU devices compute no light, only CPU "
        "devices do; name CPU devices, such as --devices=cpu0",
        name)));
  }
  return *found;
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
  auto cpus = base::machine::ReadCpuNodes();
  if (!cpus.has_value()) {
    return std::unexpected(cpus.error());
  }
  return Hardware{
      .cpus = *std::move(cpus),
      .gpus = ReadGpus(),
      .cpu_isa = base::machine::CpuVectorIsa(),
      .embree_isa = base::bridge::embree::NativeIsa(),
      .osl_batch_width = base::bridge::osl::BatchWidth(),
  };
}

std::vector<RenderDevice> RenderDevices(const Hardware& hardware) {
  std::vector<RenderDevice> devices;
  // At most every node and every GPU, usable or not.
  devices.reserve(hardware.cpus.size() +
                  (hardware.gpus.has_value() ? hardware.gpus->gpus.size() : 0));
  for (const CpuNode& node : hardware.cpus) {
    devices.push_back({
        .id = node.node,
        .name = DeviceName(node.node),
    });
  }
  if (!hardware.gpus.has_value()) {
    return devices;
  }
  for (const GpuDevice& gpu : hardware.gpus->gpus) {
    if (gpu.usability == GpuUsability::kUsable) {
      devices.push_back({
          .id = gpu.ordinal,
          .name = DeviceName(gpu.ordinal),
      });
    }
  }
  return devices;
}

bool CanRender(DeviceKind kind) { return kind == DeviceKind::kCpu; }

void WarnDevicesLeftOut(std::string_view spec,
                        std::span<const RenderDevice> devices) {
  if (!IsEveryDevice(spec)) {
    return;
  }
  std::string names;
  for (const RenderDevice& device : devices) {
    if (!CanRender(device.kind())) {
      names += names.empty() ? device.name : std::format(", {}", device.name);
    }
  }
  if (!names.empty()) {
    UMBRA_LOG_WARNING(kDevice,
                      "Rendering without {}: GPU devices compute no light, "
                      "only CPU devices do",
                      names);
  }
}

std::expected<std::vector<RenderDevice>, Error> ResolveDevices(
    std::string_view spec, std::span<const RenderDevice> devices) {
  if (IsEveryDevice(spec)) {
    std::vector<RenderDevice> every(devices.begin(), devices.end());
    std::erase_if(every, [](const RenderDevice& device) {
      return !CanRender(device.kind());
    });
    return every;
  }
  if (spec == "none") {
    return std::vector<RenderDevice>();
  }
  std::vector<RenderDevice> chosen;
  // `start <= size` lets a trailing comma yield one last, empty name. The
  // loop rejects that name.
  for (std::size_t start = 0; start <= spec.size();) {
    const std::size_t comma = std::min(spec.find(',', start), spec.size());
    const std::string_view name = spec.substr(start, comma - start);
    start = comma + 1;
    if (name.empty()) {
      return std::unexpected(DeviceError(
          std::format("--devices={}: a device name is empty", spec)));
    }
    auto found = FindDevice(name, devices);
    if (!found.has_value()) {
      return std::unexpected(found.error());
    }
    if (std::ranges::contains(chosen, name, &RenderDevice::name)) {
      return std::unexpected(
          DeviceError(std::format("device '{}' is given twice", name)));
    }
    chosen.push_back(*std::move(found));
  }
  return chosen;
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
    // The denoiser may run on any GPU the render chose.
    if (const auto* const ordinal =
            std::get_if<base::identity::CudaOrdinal>(&device.id)) {
      created.gpus.push_back({.cuda_ordinal = *ordinal, .name = device.name});
    }
  }
  return created;
}

}  // namespace umbra::devices
