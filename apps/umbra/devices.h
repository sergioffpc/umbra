// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which devices umbra can render on, and how it makes them. A device is what a
// render runs on (include/umbra/device/pipeline/device.h). There are two kinds
// (docs/adr/0004-render-devices.md):
//
// - cpu0, cpu1, …: one per NUMA node with CPUs, a group of cores with memory of
//   its own (include/umbra/base/machine/cpu_topology.h);
// - gpu0, gpu1, …: one per GPU that umbra can use. The number is the CUDA
//   ordinal, the place of the GPU in the list of NVIDIA's library CUDA.
//
// A command goes from the machine to its devices in steps:
//
//   ReadHardware ──▶ RenderDevices ──▶ ResolveDevices ──▶ CreateDevices
//   what the         the names that    the devices that   the devices,
//   machine has      it can offer      --devices picks    ready to render
//
// `umbra render` and `umbra join` choose with --devices. `umbra devices` stops
// after the first step, and shows the hardware (device_listing.h). Names and
// devices are apart, so that a wrong name in --devices shows before any device
// is made.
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
// ParseDevices reads the value, and needs no machine to refuse a wrong one. So
// the options are checked before anything starts, and a dry run checks them for
// a render on another machine. ResolveDevices then finds the devices on this
// machine.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// What a render device is: the CPUs of one NUMA node with the memory local to
// it, or one CUDA GPU with its own memory.
using contract::metric::DeviceKind;

// The hardware of the machine as umbra sees it. `umbra devices` shows it,
// and a render chooses its devices from it. A command reads it once.
struct Hardware {
  // The NUMA nodes with CPUs, by node number. Never empty once read.
  std::vector<base::machine::CpuNode> cpus;
  // The GPUs, or why there are none, such as no module or no driver, or no
  // look for them (ReadHardwareFor).
  std::expected<device::gpu::GpuDevices, base::core::Error> gpus;
  // The CPU's widest vector ISA ("AVX2", "NEON").
  std::string_view cpu_isa;
  // The ISA that Embree chose ("AVX2", "2xNEON").
  std::string_view embree_isa;
  // The widest batch that OSL shades, or 0 when OSL shades no batch.
  int osl_batch_width = 0;
};

// Reads the hardware: the CPU topology from sysfs, the GPUs from the GPU
// module, and what Embree and OSL chose. The libraries must be initialized
// first. Fails when sysfs describes no CPU.
[[nodiscard]] std::expected<Hardware, base::core::Error> ReadHardware();

// Reads the hardware as ReadHardware does, for a process that renders on
// devices of `kind` alone. For CPU devices, it does not look for GPUs, and
// `gpus` says so. Such a process never loads the GPU module.
[[nodiscard]] std::expected<Hardware, base::core::Error> ReadHardwareFor(
    DeviceKind kind);

// The name of a render device: "cpu0" for NUMA node 0, "gpu0" for CUDA
// ordinal 0.
[[nodiscard]] std::string DeviceName(base::identity::NumaNode node);
[[nodiscard]] std::string DeviceName(base::identity::CudaOrdinal ordinal);

// A device of the machine as --devices names it, before it is created.
struct RenderDevice {
  // What the device runs on: the NUMA node of a CPU device, or the CUDA
  // ordinal of a GPU device.
  std::variant<base::identity::NumaNode, base::identity::CudaOrdinal> id;
  // The device's DeviceName.
  std::string name;

  // The device's kind, which `id` decides.
  [[nodiscard]] DeviceKind kind() const {
    return std::holds_alternative<base::identity::NumaNode>(id)
               ? DeviceKind::kCpu
               : DeviceKind::kGpu;
  }
};

// The devices of `hardware` that --devices can name: the CPU nodes, then
// the usable GPUs.
[[nodiscard]] std::vector<RenderDevice> RenderDevices(const Hardware& hardware);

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
  DeviceKind kind = DeviceKind::kCpu;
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

// The devices of `hardware` that `choice` asks for: every one of its kind in
// the order of RenderDevices, those that it names in its order, or none. Fails
// with kInvalidArgument when the machine has no device of a name. Fails so too
// when every GPU is asked for and none is usable: a render on GPUs never falls
// back to the CPUs.
[[nodiscard]] std::expected<std::vector<RenderDevice>, base::core::Error>
ResolveDevices(const DeviceChoice& choice, const Hardware& hardware);

// The devices of a render, made from the RenderDevices it chose. It also holds
// the GPU module, the library with umbra's code for GPUs, which makes the GPU
// devices (include/umbra/device/gpu/module.h). The module outlives them.
struct CreatedDevices {
  // The GPU module, loaded only when the render chose a GPU device. It is
  // declared before `owned`, so it is destroyed after the GPU devices it
  // made.
  std::optional<device::gpu::Module> module;
  // The devices, owned here for the whole render.
  std::vector<std::unique_ptr<device::pipeline::Device>> owned;
  // The devices of `owned`, in its order. The render commits to them.
  std::vector<device::pipeline::Device*> devices;
};

// Creates the devices that `chosen` names, in its order, for a render to
// commit to. Each CPU node gets a CPU device. Each GPU gets a GPU device,
// made through the GPU module. The module loads only when `chosen` has a
// GPU. Fails with the cause, naming the device, when the module cannot be
// loaded or a GPU cannot be used.
[[nodiscard]] std::expected<CreatedDevices, base::core::Error> CreateDevices(
    std::span<const RenderDevice> chosen);

}  // namespace umbra::devices

UMBRA_ASSUME_NONNULL_END
