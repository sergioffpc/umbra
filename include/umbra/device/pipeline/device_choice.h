// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which devices of a machine a render runs on, as --devices chooses them. A
// device is what a render runs on (include/umbra/device/pipeline/device.h).
//
// The problem. A machine has several devices, and a user wants to render on
// some of them: on every one, on those of one kind, or on a few by name. The
// choice is checked on one machine, and the render may run on another. So a
// wrong value has to be refused before any machine is looked at.
//
// The solution. The choice is made in two steps. ParseDevices reads the value
// of --devices, and needs no machine to refuse a wrong one. ResolveDevices
// then finds the chosen devices among those that a machine has:
//
//   "gpu0,gpu3" ──▶ ParseDevices ──▶ ResolveDevices ──▶ gpu0, gpu3
//                   what is asked    with the devices   the devices to
//                   for              of the machine     render on
//
// Names. A device has a name that says its kind and its number, such as cpu0
// or gpu3. include/umbra/contract/metric/device_kind.h owns the names.
//
// One kind. A run renders on CPU devices or on GPU devices, never on both
// (include/umbra/contract/metric/device_kind.h). So every value of --devices
// says one kind, also when it names no device:
//
//   value                  devices                   kind
//   not given, all,cpu     every CPU node            CPU
//   all,gpu                every usable GPU          GPU
//   cpu0,cpu1              those named               CPU
//   gpu0,gpu3              those named               GPU
//   none,cpu               none                      CPU
//   none,gpu               none                      GPU
//
// Names and devices are apart: a RenderDevice names a device, and creates
// none. So a wrong name in --devices shows before any device is made.

#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/contract/metric/device_kind.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// A device of the machine as --devices names it, before it is created.
struct RenderDevice {
  // What the device runs on: the NUMA node of a CPU device, or the CUDA
  // ordinal of a GPU device.
  std::variant<base::identity::NumaNode, base::identity::CudaOrdinal> id;
  // The device's name, as contract::metric::DeviceName gives it.
  std::string name;

  // The device's kind, which `id` decides.
  [[nodiscard]] contract::metric::DeviceKind kind() const {
    return std::holds_alternative<base::identity::NumaNode>(id)
               ? contract::metric::DeviceKind::kCpu
               : contract::metric::DeviceKind::kGpu;
  }
};

// The devices that a machine offers to a render.
struct MachineDevices {
  // The NUMA nodes with CPUs, by node number. Never empty: a machine that
  // runs umbra has one.
  std::vector<base::identity::NumaNode> cpus;
  // The GPUs that umbra can use, in the order of their CUDA ordinals.
  std::vector<base::identity::CudaOrdinal> gpus;
  // Why `gpus` is empty, in a few words: "the machine has none". The refusal
  // of a render on every GPU quotes it. Read only when `gpus` is empty.
  std::string no_gpu_reason;
};

// The devices of `machine` that --devices can name: the CPU nodes, then the
// usable GPUs.
[[nodiscard]] std::vector<RenderDevice> RenderDevices(
    const MachineDevices& machine);

// Which devices of its kind a DeviceChoice picks.
enum class DevicePick : std::uint8_t {
  // Every CPU node, or every usable GPU.
  kAll,
  // None. `umbra render` then forks no render node of its own, and renders with
  // its cluster's render nodes alone.
  kNone,
  // Those that it names.
  kNamed,
};

// What a value of --devices asks for. It says nothing of the machine, which may
// lack the devices.
struct DeviceChoice {
  // The kind of every device.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // Which devices of the kind.
  DevicePick pick = DevicePick::kAll;
  // The names of the devices in the order given, for kNamed. Each is there
  // once.
  std::vector<std::string> names;
};

// Reads `spec`, a value of --devices. An empty `spec` stands for the option not
// given, and reads as "all,cpu". Fails with kInvalidArgument, with a message
// that says what to write instead, on:
// - none or all without a kind, or a kind without either;
// - a name beside none, all or a kind;
// - names of both kinds;
// - an empty or repeated name, or one that is of no device, such as "tpu0".
[[nodiscard]] std::expected<DeviceChoice, base::core::Error> ParseDevices(
    std::string_view spec);

// The devices of `machine` that `choice` asks for: every one of its kind in
// the order of RenderDevices, those that it names in its order, or none. Fails
// with kInvalidArgument when the machine has no device of a name. Fails so too
// when every GPU is asked for and none is usable: a render on GPUs never falls
// back to the CPUs.
[[nodiscard]] std::expected<std::vector<RenderDevice>, base::core::Error>
ResolveDevices(const DeviceChoice& choice, const MachineDevices& machine);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
