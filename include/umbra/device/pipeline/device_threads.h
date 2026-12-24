// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// OnEachDevice: runs one piece of work on every device at the same time, and
// waits until all of them are done.
//
// The problem. A device works when a thread of the host calls it, and the call
// returns once the work is done (include/umbra/device/pipeline/device.h). If
// one thread called the devices in turn, only one device would work at a time,
// and the others would stand idle.
//
// The solution. Each device gets a host thread of its own for as long as the
// work lasts. With two devices:
//
//                      ┌─ device-0 ── work(cpu0) ─────────────┐
//   calling thread ────┤                                      ├──── result
//                      └─ device-1 ── work(gpu0) ── it waits ─┘
//
// The calling thread waits for the slowest device. A device that fails does not
// stop the others.
//
// This one thread is not what computes the image. It only drives the device. A
// CPU device shares its work among the cores of its NUMA node, and a GPU among
// its own threads.
//
// Each thread sets itself up before it works, as every thread of umbra does
// (include/umbra/base/thread/thread_setup.h).
//
// Who uses it. The frame pipeline calls it once for a whole render. The work of
// each device is then a loop over all the frames
// (include/umbra/device/pipeline/frame_render.h). The benchmarks call it for
// one render product (benchmarks/device/pipeline/render_throughput.h).

#pragma once

#include <expected>
#include <functional>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// What a device does on its thread, such as commit a change set, render a
// product, or go through every frame of a render. The work must be safe to
// call on several devices at once, each from its own thread.
using DeviceWork =
    std::function<std::expected<void, base::core::Error>(Device&)>;

// Runs `work` on every device of `devices` in parallel. Each device runs on a
// host thread of its own, which is set up first (ConfigureThread). Once all are
// done, fails if any device failed. When several did, the error is that of the
// one that comes first in `devices`, whichever failed first in time. The error
// names that device.
[[nodiscard]] std::expected<void, base::core::Error> OnEachDevice(
    std::span<Device* const> devices, const DeviceWork& work);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
