// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One host thread per device: how the render delegate, and a render node of a
// distributed render, have every device commit and render at the same
// time.
//
// Each device works from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md) and parallelizes
// inside itself, a CPU device over its NUMA node's cores and a GPU over its
// own; what the host adds is one thread per device that drives it, so that
// all devices commit, or render a product's sample passes, at once, and the
// call returns when the slowest is done (see
// include/umbra/device/device.h). Each thread is first configured as
// every umbra thread is (include/umbra/core/thread_setup.h): the floating
// point modes every thread of the render shares, and its crash stack.

#ifndef UMBRA_DEVICE_DEVICE_THREADS_H_
#define UMBRA_DEVICE_DEVICE_THREADS_H_

#include <expected>
#include <functional>
#include <span>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What a device does on its thread: commit a change set, or render a
// product. It must be safe to call on several devices at once, each from
// its own thread.
using DeviceWork = std::function<std::expected<void, core::Error>(Device&)>;

// Runs `work` on every device of `devices` in parallel, each on a host
// thread of its own whose floating point is configured first (FTZ/DAZ).
// Once all are done, fails with the error of the first, in their order,
// that fails, naming its device.
[[nodiscard]] std::expected<void, core::Error> OnEachDevice(
    std::span<Device* const> devices, const DeviceWork& work);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_DEVICE_THREADS_H_
