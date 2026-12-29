// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a value of --devices is read, and how its devices are found on a machine.
// What the value means is in include/umbra/device/pipeline/device_choice.h.
//
// 1. ParseDevices splits --devices at commas. A value with none, all or a kind
//    has to be one of these with one kind after it. In any other value, each
//    part is the name of a device, whose first letters say its kind. It rejects
//    empty and repeated names, and names of both kinds.
// 2. RenderDevices names a device for every CPU node. Then it names one for
//    every usable GPU, in CUDA ordinal order.
// 3. ResolveDevices gives every device of the kind, or looks each name up in
//    the order given.

#include "umbra/device/pipeline/device_choice.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/contract/metric/device_kind.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::contract::metric::DeviceKind;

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

// The device of `devices` named `name`. Fails when there is none.
std::expected<RenderDevice, Error> FindDevice(
    std::string_view name, std::span<const RenderDevice> devices) {
  const auto found = std::ranges::find(devices, name, &RenderDevice::name);
  if (found == devices.end()) {
    return std::unexpected(UnknownDevice(name));
  }
  return *found;
}

}  // namespace

std::vector<RenderDevice> RenderDevices(const MachineDevices& machine) {
  std::vector<RenderDevice> devices;
  devices.reserve(machine.cpus.size() + machine.gpus.size());
  for (const base::identity::NumaNode node : machine.cpus) {
    devices.push_back({
        .id = node,
        .name = contract::metric::DeviceName(node),
    });
  }
  for (const base::identity::CudaOrdinal ordinal : machine.gpus) {
    devices.push_back({
        .id = ordinal,
        .name = contract::metric::DeviceName(ordinal),
    });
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
    const DeviceChoice& choice, const MachineDevices& machine) {
  std::vector<RenderDevice> chosen;
  if (choice.pick == DevicePick::kNone) {
    return chosen;
  }
  const std::vector<RenderDevice> devices = RenderDevices(machine);
  if (choice.pick == DevicePick::kAll) {
    std::ranges::copy_if(devices, std::back_inserter(chosen),
                         [&choice](const RenderDevice& device) {
                           return device.kind() == choice.kind;
                         });
    if (chosen.empty()) {
      return std::unexpected(DeviceError(std::format(
          "--devices=all,gpu: no usable GPU: {}; run umbra devices to list the "
          "devices",
          machine.no_gpu_reason)));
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

}  // namespace umbra::device::pipeline
