// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The devices umbra renders on (docs/adr/0004-render-devices.md): one per
// NUMA node with CPUs (cpu0, cpu1, …) and one per usable GPU, by CUDA ordinal
// (gpu0, gpu1, …). umbra reads the hardware behind them, a render picks them
// with --devices, and they are created here; `umbra devices` lists them
// (see device_listing.h).
//
// A device renders a render product's sample passes from render data in
// its own memory, taking them from a counter every device of the render
// shares. See include/umbra/device/device.h and
// include/umbra/device/pass_counter.h. The CPU topology behind the cpu
// devices is described in include/umbra/core/cpu_topology.h.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/cpu_topology.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/render/denoiser.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// The hardware of the machine, as umbra sees it: what `umbra devices`
// shows, and what a render chooses its devices from. Read once per command.
struct Hardware {
  // The NUMA nodes with CPUs, by node number; never empty once read.
  std::vector<core::CpuNode> cpus;
  // The GPUs, or why there are none (no module, no driver).
  std::expected<device::gpu::GpuDevices, core::Error> gpus;
  // The CPU's widest vector ISA ("AVX2", "NEON").
  std::string_view cpu_isa;
  // The ISA Embree chose ("AVX2", "2xNEON").
  std::string_view embree_isa;
  // The widest batch OSL shades, or 0.
  int osl_batch_width = 0;
};

// Reads the hardware: the CPU topology from sysfs, the GPUs from the GPU
// module, and what Embree and OSL chose. The libraries must be initialized.
// Fails when no CPU is described.
[[nodiscard]] std::expected<Hardware, core::Error> ReadHardware();

// What a render device is.
enum class DeviceKind : std::uint8_t {
  // The CPUs of one NUMA node, with the memory local to it.
  kCpu,
  // One CUDA GPU, with its own memory.
  kGpu,
};

// The name of a render device: "cpu0" for NUMA node 0, "gpu0" for CUDA
// ordinal 0.
[[nodiscard]] std::string DeviceName(DeviceKind kind, int index);

// A device of the machine, as --devices names it; not yet created.
struct RenderDevice {
  // Whether `index` is a NUMA node or a CUDA ordinal.
  DeviceKind kind = DeviceKind::kCpu;
  // The NUMA node for a CPU, the CUDA ordinal for a GPU.
  int index = 0;
  // Its DeviceName.
  std::string name;
};

// The devices of `hardware` that --devices can name: the CPU nodes, then the
// usable GPUs.
[[nodiscard]] std::vector<RenderDevice> RenderDevices(const Hardware& hardware);

// Whether a render may use the devices of `kind`. CPU devices compute the light
// of a scene. GPU devices compute none: they show the base color of what each
// camera ray meets (include/umbra/integrator/placeholder.h). The devices of a
// frame share its passes, so a GPU next to a CPU would mix two images.
[[nodiscard]] bool CanRender(DeviceKind kind);

// The devices a --devices value names ("cpu0,cpu1"), in its order, among
// `devices`. "all" and an empty `spec` give every device a render may use (see
// CanRender). "none" gives no device: only `umbra render` takes it, to fork no
// render node of its own and render with the render nodes of its cluster alone.
// Fails with kInvalidArgument on an empty, unknown or repeated name, and on the
// name of a device that a render may not use.
[[nodiscard]] std::expected<std::vector<RenderDevice>, core::Error>
ResolveDevices(std::string_view spec, std::span<const RenderDevice> devices);

// Warns, once, of the devices among `devices` that the --devices value `spec`
// leaves out because a render may not use them, and says why. Only "all" and an
// empty `spec` leave any out.
void WarnDevicesLeftOut(std::string_view spec,
                        std::span<const RenderDevice> devices);

// The devices of a render, made from the RenderDevices it chose, and the GPU
// module the GPU devices are made through, which outlives them.
struct CreatedDevices {
  // The GPU module, loaded only when a GPU device was chosen. Declared before
  // `owned` so that it is destroyed after the GPU devices made through it.
  std::optional<device::gpu::Module> module;
  // The devices, owned here for the whole render.
  std::vector<std::unique_ptr<device::Device>> owned;
  // The devices of `owned`, in its order, which the render commits to.
  std::vector<device::Device*> devices;
  // The GPUs among them, which the denoiser chooses from (see
  // include/umbra/render/denoiser.h).
  std::vector<render::Gpu> gpus;
};

// The devices that `chosen` names, in its order, which a render commits to:
// a CPU device for each CPU node, and a GPU device for each GPU, made
// through the GPU module, which is loaded only when `chosen` has a GPU. Fails
// with the cause, naming the device, when the module cannot be loaded or a
// GPU cannot be used.
[[nodiscard]] std::expected<CreatedDevices, core::Error> CreateDevices(
    std::span<const RenderDevice> chosen);

}  // namespace umbra::devices

UMBRA_ASSUME_NONNULL_END
