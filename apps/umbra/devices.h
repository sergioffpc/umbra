// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which devices this machine has for a render, and how umbra makes them. A
// device is what a render runs on (include/umbra/device/pipeline/device.h).
// include/umbra/device/pipeline/device_choice.h says how --devices names and
// chooses the devices. This file reads the machine for it, and makes the
// devices that it chose.
//
// A command goes from the machine to its devices in steps:
//
//   ReadHardware ──▶ RenderDevices ──▶ ResolveDevices ──▶ CreateDevices
//   what the         the names that    the devices that   the devices,
//   machine has      it can offer      --devices picks    ready to render
//
// `umbra render` and `umbra join` choose with --devices. `umbra devices` stops
// after the first step, and shows the hardware (device_listing.h).

#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/device_choice.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// What a render device is: the CPUs of one NUMA node with the memory local to
// it, or one CUDA GPU with its own memory.
using contract::metric::DeviceKind;

// What --devices asks for, and the devices that it names. Their owner is
// include/umbra/device/pipeline/device_choice.h.
using device::pipeline::DeviceChoice;
using device::pipeline::DevicePick;
using device::pipeline::ParseDevices;
using device::pipeline::RenderDevice;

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

// The devices of `hardware` that --devices can name, as
// device::pipeline::RenderDevices gives them.
[[nodiscard]] std::vector<RenderDevice> RenderDevices(const Hardware& hardware);

// The devices of `hardware` that `choice` asks for. Fails as
// device::pipeline::ResolveDevices does.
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
