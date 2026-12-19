// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One host thread per device. The render delegate, and a render node of a
// distributed render, use it to have every device commit and render at the
// same time.
//
// Each device works from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). Each device also
// runs in parallel inside itself: a CPU device over its NUMA node's cores,
// and a GPU over its own. The host adds one thread per device, which drives
// the device. So all devices commit, or render a product's sample passes,
// at once. The call returns when the slowest device is done (see
// include/umbra/device/pipeline/device.h). Each thread is first configured as
// every umbra thread is (include/umbra/base/thread/thread_setup.h). The
// configuration sets the floating point modes that every thread of the render
// shares, and the thread's crash stack.

#pragma once

#include <expected>
#include <functional>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// What a device does on its thread: commit a change set, or render a
// product. The work must be safe to call on several devices at once, each
// from its own thread.
using DeviceWork =
    std::function<std::expected<void, base::core::Error>(Device&)>;

// Runs `work` on every device of `devices` in parallel. Each device runs on
// a host thread of its own, whose floating point is configured first
// (FTZ/DAZ). Once all are done, fails with the error of the first device
// that fails, in the devices' order. The error names that device.
[[nodiscard]] std::expected<void, base::core::Error> OnEachDevice(
    std::span<Device* const> devices, const DeviceWork& work);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
