// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device that runs out of memory at every commit, for the tests of what a
// frame says when a device's memory is full
// (tests/render/frontend/session/frames_in_progress_test.cc).
//
// The tests of the session are built with RTTI, as the session is, and the
// devices without it. A class that derives from a device needs the device's
// type_info under RTTI, which a device built without it does not have. So the
// device is made in full_gpu.cc, which is built without RTTI, and the tests
// see it through the Device interface alone.

#pragma once

#include <memory>

#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session::testing {

// A GPU named gpu0, of 16 MiB, whose every commit fails with
// kResourceExhausted, "cudaMalloc failed". Its last commit held 13.5 MiB as it
// failed: textures 9 MiB, structures 3 MiB, points 1 MiB and cameras 0.5 MiB.
[[nodiscard]] std::unique_ptr<device::pipeline::Device> MakeFullGpu();

}  // namespace umbra::render::frontend::session::testing

UMBRA_ASSUME_NONNULL_END
