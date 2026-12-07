// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra shows of its devices (docs/adr/0004-render-devices.md): the
// output of `umbra devices`, every device with the hardware behind it, and
// the devices of the block a render starts with
// (docs/adr/0002-cli-diagnostics-on-stderr.md).
//
// The cache sizes and NUMA nodes it shows are those a device's renders
// depend on: a CPU device renders from the memory of its own node. See
// include/umbra/device/device.h and include/umbra/core/cpu_topology.h.

#ifndef UMBRA_APPS_UMBRA_DEVICE_LISTING_H_
#define UMBRA_APPS_UMBRA_DEVICE_LISTING_H_

#include <span>
#include <string>

#include "devices.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::devices {

// The output of `umbra devices`, on stdout: every device and the hardware
// behind it (a CPU node's model, cores, threads, memory, caches and vector
// ISAs; a GPU's name, compute capability, memory, NUMA node and driver),
// and the GPUs umbra cannot use, named "-", with the reason; a "gpu  none"
// line when there is no GPU at all. Each line ends with a newline.
[[nodiscard]] std::string FormatHardware(const Hardware& hardware);

// The lines of the block a render starts with, one per device in `chosen`:
// "  cpu0  AMD Ryzen Threadripper PRO 3975WX, 64 threads",
// "  gpu0  NVIDIA GeForce RTX 5070 Ti, 15.5 GiB".
[[nodiscard]] std::string FormatRenderDevices(
    const Hardware& hardware, std::span<const RenderDevice> chosen);

// The hardware behind `device`: its CPU node's model ("AMD Ryzen
// Threadripper PRO 3975WX") or its GPU's name ("NVIDIA GeForce RTX 5070
// Ti"); empty when `hardware` does not hold it.
[[nodiscard]] std::string DeviceModel(const Hardware& hardware,
                                      const RenderDevice& device);

}  // namespace umbra::devices

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_DEVICE_LISTING_H_
