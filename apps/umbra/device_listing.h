// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra shows of its devices (docs/adr/0004-render-devices.md). It
// formats the output of `umbra devices`, every device with the hardware
// behind it. It also formats the devices in the block that a render starts
// with (docs/adr/0002-cli-diagnostics-on-stderr.md).
//
// The listing shows the cache sizes and NUMA nodes that a device's renders
// depend on. A CPU device renders from the memory of its own node. See
// include/umbra/device/pipeline/device.h and
// include/umbra/base/machine/cpu_topology.h.

#pragma once

#include <span>
#include <string>

#include "devices.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// The output of `umbra devices`, on stdout. It holds every device and the
// hardware behind it:
// - for a CPU node, its model, cores, threads, memory, caches and vector
//   ISAs;
// - for a GPU, its name, compute capability, memory, NUMA node and driver.
// The GPUs that umbra cannot use are named "-", with the reason. A
// "gpu  none" line stands for no GPU at all. Each line ends with a
// newline.
[[nodiscard]] std::string FormatHardware(const Hardware& hardware);

// The lines of the block that a render starts with, one per device in
// `chosen`:
//
//   "  cpu0  AMD Ryzen Threadripper PRO 3975WX, 64 threads"
//   "  gpu0  NVIDIA GeForce RTX 5070 Ti, 15.5 GiB"
[[nodiscard]] std::string FormatRenderDevices(
    const Hardware& hardware, std::span<const RenderDevice> chosen);

}  // namespace umbra::devices

UMBRA_ASSUME_NONNULL_END
