// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices that umbra renders on (docs/adr/0004-render-devices.md).
// There is one device per NUMA node with CPUs (cpu0, cpu1, …). There is one
// per usable GPU, by CUDA ordinal (gpu0, gpu1, …). This file reads the
// hardware behind the devices, and creates the devices. A render picks them
// with --devices. `umbra devices` lists them (see device_listing.h).
//
// A device renders a render product's sample passes from render data in its
// own memory. It takes the passes from a counter that every device of the
// render shares. See include/umbra/device/pipeline/device.h and
// include/umbra/contract/pass/pass_counter.h.
// include/umbra/base/machine/cpu_topology.h describes the CPU topology behind
// the cpu devices.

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
#include "umbra/coordinator/image/denoiser.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// The hardware of the machine as umbra sees it. `umbra devices` shows it,
// and a render chooses its devices from it. A command reads it once.
struct Hardware {
  // The NUMA nodes with CPUs, by node number. Never empty once read.
  std::vector<base::machine::CpuNode> cpus;
  // The GPUs, or why there are none, such as no module or no driver.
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

// What a render device is.
enum class DeviceKind : std::uint8_t {
  // The CPUs of one NUMA node, with the memory local to it.
  kCpu,
  // One CUDA GPU, with its own memory.
  kGpu,
};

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

// Whether a render may use the devices of `kind`. CPU devices compute the
// light of a scene. GPU devices compute no light. They show the base color
// of what each camera ray meets
// (include/umbra/render/backend/integrator/placeholder.h). The devices of a
// frame share its passes. So a GPU next to a CPU would mix two images.
[[nodiscard]] bool CanRender(DeviceKind kind);

// The devices among `devices` that the --devices value `spec` names
// ("cpu0,cpu1"), in its order. "all" and an empty `spec` give every device
// a render may use (see CanRender). "none" gives no device. Only
// `umbra render` takes "none": it then forks no render node of its own, and
// renders with its cluster's render nodes alone. Fails with
// kInvalidArgument on an empty, unknown or repeated name. Fails the same on
// the name of a device that a render may not use.
[[nodiscard]] std::expected<std::vector<RenderDevice>, base::core::Error>
ResolveDevices(std::string_view spec, std::span<const RenderDevice> devices);

// Warns once of the devices among `devices` that the --devices value `spec`
// leaves out because a render may not use them, and says why. Only "all"
// and an empty `spec` leave any out.
void WarnDevicesLeftOut(std::string_view spec,
                        std::span<const RenderDevice> devices);

// The devices of a render, made from the RenderDevices it chose. It holds
// too the GPU module that makes the GPU devices, which outlives them.
struct CreatedDevices {
  // The GPU module, loaded only when the render chose a GPU device. It is
  // declared before `owned`, so it is destroyed after the GPU devices it
  // made.
  std::optional<device::gpu::Module> module;
  // The devices, owned here for the whole render.
  std::vector<std::unique_ptr<device::pipeline::Device>> owned;
  // The devices of `owned`, in its order. The render commits to them.
  std::vector<device::pipeline::Device*> devices;
  // The GPUs among the devices. The denoiser chooses from them (see
  // include/umbra/coordinator/image/denoiser.h).
  std::vector<coordinator::image::Gpu> gpus;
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
