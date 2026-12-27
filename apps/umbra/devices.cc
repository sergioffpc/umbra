// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app finds and creates its render devices. See devices.h.
//
// 1. ReadHardware reads the CPU nodes from sysfs, the files in which Linux
//    describes the hardware. It asks the GPU module, the library with umbra's
//    code for GPUs, to describe the GPUs. A missing module or driver is not a
//    failure: `gpus` then holds the reason. amd64 and arm64 ask alike
//    (docs/adr/0062-gpu-devices-on-both-architectures.md).
// 2. RenderDevices names a device for every CPU node. Then it names one for
//    every GPU that the module calls usable, in CUDA ordinal order.
// 3. ParseDevices splits --devices at commas. A value with none, all or a kind
//    has to be one of these with one kind after it. In any other value, each
//    part is the name of a device, whose first letters say its kind. It rejects
//    empty and repeated names, and names of both kinds.
// 4. ResolveDevices gives every device of the kind, or looks each name up in
//    the order given.
// 5. CreateDevices makes a CPU device per chosen node and a GPU device per
//    chosen GPU. It loads the GPU module at the first GPU only.

#include "devices.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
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

// The error of a --devices value that names no device, or a device twice.
// Its code, kInvalidArgument, makes it a usage error.
Error DeviceError(std::string message) {
  return {ErrorCode::kInvalidArgument, std::move(message)};
}

// Whether `part`, a part of a --devices value, is `none` or `all`.
bool IsPick(std::string_view part) { return part == "none" || part == "all"; }

// Whether `part`, a part of a --devices value, is a kind of device.
bool IsKind(std::string_view part) {
  return contract::metric::DeviceKindOfName(part).has_value();
}

// The kind of the device that `name` names: its first letters, before a number.
// None when `name` is of no device.
std::optional<DeviceKind> KindOfName(std::string_view name) {
  for (const DeviceKind kind : {DeviceKind::kCpu, DeviceKind::kGpu}) {
    const std::string_view prefix = contract::metric::DeviceKindName(kind);
    if (!name.starts_with(prefix)) {
      continue;
    }
    const std::string_view number = name.substr(prefix.size());
    if (!number.empty() && std::ranges::all_of(number, [](char digit) {
          return digit >= '0' && digit <= '9';
        })) {
      return kind;
    }
  }
  return std::nullopt;
}

// The parts of `spec` between its commas. A comma at the end gives one last,
// empty part.
std::vector<std::string_view> PartsOf(std::string_view spec) {
  std::vector<std::string_view> parts;
  for (std::size_t start = 0; start <= spec.size();) {
    const std::size_t comma = std::min(spec.find(',', start), spec.size());
    parts.push_back(spec.substr(start, comma - start));
    start = comma + 1;
  }
  return parts;
}

// Reads `parts`, the parts of `spec`, at least one of which is none, all or a
// kind. Only none or all with one kind after it is a value. Each error says
// what to write instead.
std::expected<DeviceChoice, Error> ParsePick(
    std::string_view spec, std::span<const std::string_view> parts) {
  const std::string_view first = parts.front();
  if (parts.size() == 1 && IsPick(first)) {
    return std::unexpected(
        DeviceError(std::format("--devices={0} needs a kind of device: write "
                                "--devices={0},cpu or --devices={0},gpu",
                                first)));
  }
  if (parts.size() == 1) {
    return std::unexpected(DeviceError(std::format(
        "--devices={0} names no device: write --devices=all,{0} for every one, "
        "or a name, as in --devices={0}0",
        first)));
  }
  const auto kind = contract::metric::DeviceKindOfName(parts.back());
  if (parts.size() != 2 || !IsPick(first) || !kind.has_value()) {
    return std::unexpected(DeviceError(std::format(
        "--devices={}: write all or none with one kind, as in "
        "--devices=all,gpu, or names alone, as in --devices=gpu0,gpu1",
        spec)));
  }
  return DeviceChoice{
      .kind = *kind,
      .pick = first == "all" ? DevicePick::kAll : DevicePick::kNone,
      .names = {},
  };
}

// The error of a device `name` that is not one of the machine's.
Error UnknownDevice(std::string_view name) {
  return DeviceError(
      std::format("unknown device '{}'; run umbra devices to list them", name));
}

// The names of `parts` that are of a device of `kind`, joined by commas.
std::string NamesOfKind(std::span<const std::string_view> parts,
                        DeviceKind kind) {
  std::string names;
  for (const std::string_view part : parts) {
    if (KindOfName(part) == kind) {
      names += (names.empty() ? "" : ",") + std::string(part);
    }
  }
  return names;
}

// Reads `parts`, the parts of `spec`, each the name of a device.
std::expected<DeviceChoice, Error> ParseNames(
    std::string_view spec, std::span<const std::string_view> parts) {
  DeviceChoice choice{.kind = {}, .pick = DevicePick::kNamed, .names = {}};
  for (const std::string_view name : parts) {
    if (name.empty()) {
      return std::unexpected(DeviceError(
          std::format("--devices={}: a device name is empty", spec)));
    }
    if (!KindOfName(name).has_value()) {
      return std::unexpected(UnknownDevice(name));
    }
    if (std::ranges::contains(choice.names, name)) {
      return std::unexpected(
          DeviceError(std::format("device '{}' is given twice", name)));
    }
    choice.names.emplace_back(name);
  }
  const std::string cpus = NamesOfKind(parts, DeviceKind::kCpu);
  const std::string gpus = NamesOfKind(parts, DeviceKind::kGpu);
  if (!cpus.empty() && !gpus.empty()) {
    return std::unexpected(DeviceError(std::format(
        "--devices={}: a run renders on CPU devices or on GPU devices, never "
        "on both: write --devices={} or --devices={}",
        spec, cpus, gpus)));
  }
  choice.kind = gpus.empty() ? DeviceKind::kCpu : DeviceKind::kGpu;
  return choice;
}

// Why no GPU of `hardware` is usable, in a few words.
std::string NoGpuReason(const Hardware& hardware) {
  if (!hardware.gpus.has_value()) {
    return std::string(hardware.gpus.error().message());
  }
  return hardware.gpus->gpus.empty() ? "the machine has none"
                                     : "umbra cannot use those it has";
}

// The device of `devices` named `name`. Fails when there is none.
std::expected<RenderDevice, Error> FindDevice(
    std::string_view name, std::span<const RenderDevice> devices) {
  const auto found = std::ranges::find(devices, name, &RenderDevice::name);
  if (found == devices.end()) {
    return std::unexpected(UnknownDevice(name));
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

std::expected<DeviceChoice, Error> ParseDevices(std::string_view spec) {
  if (spec.empty()) {
    return DeviceChoice{
        .kind = DeviceKind::kCpu,
        .pick = DevicePick::kAll,
        .names = {},
    };
  }
  const std::vector<std::string_view> parts = PartsOf(spec);
  return std::ranges::any_of(parts, IsPick) ||
                 std::ranges::any_of(parts, IsKind)
             ? ParsePick(spec, parts)
             : ParseNames(spec, parts);
}

std::expected<std::vector<RenderDevice>, Error> ResolveDevices(
    const DeviceChoice& choice, const Hardware& hardware) {
  std::vector<RenderDevice> chosen;
  if (choice.pick == DevicePick::kNone) {
    return chosen;
  }
  const std::vector<RenderDevice> devices = RenderDevices(hardware);
  if (choice.pick == DevicePick::kAll) {
    std::ranges::copy_if(devices, std::back_inserter(chosen),
                         [&choice](const RenderDevice& device) {
                           return device.kind() == choice.kind;
                         });
    if (chosen.empty()) {
      return std::unexpected(DeviceError(std::format(
          "--devices=all,gpu: no usable GPU: {}; run umbra devices to list the "
          "devices",
          NoGpuReason(hardware))));
    }
    return chosen;
  }
  for (const std::string& name : choice.names) {
    auto found = FindDevice(name, devices);
    if (!found.has_value()) {
      return std::unexpected(found.error());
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
  }
  return created;
}

}  // namespace umbra::devices
