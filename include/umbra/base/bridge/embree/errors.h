// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Embree's errors as umbra's.
//
// How Embree fails. A call to Embree does not say whether it failed. Embree
// records the error on the Embree device, and it waits there until someone
// reads it. Each thread has an error of its own. Building an acceleration
// structure takes a series of calls: make a scene, attach the geometry, commit.
// So the code makes them all, and checks once at the end. See
// src/device/cpu/trace.h for what the CPU device builds.
//
// What the error becomes. A build that fails is kUnavailable, with Embree's
// message. A build that runs out of memory is kResourceExhausted, because umbra
// can go on without that device: it sits out the rest of the run
// (include/umbra/device/pipeline/device.h).

#pragma once

#include <embree4/rtcore_device.h>

#include <expected>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::embree {

// The error of a build of `what` that failed with `code`. The error is
// kResourceExhausted for RTC_ERROR_OUT_OF_MEMORY, and kUnavailable otherwise.
// Its message is "Embree cannot build <what>: <Embree's text for code>".
// `what` names the prototype's path, "a light" or "the TLAS".
[[nodiscard]] core::Error BuildError(RTCError code, std::string_view what);

// Embree's error on the calling thread, as the error of a build of `what`.
// Reading the error clears it.
[[nodiscard]] core::Error BuildError(RTCDevice device, std::string_view what);

// Fails with Embree's error on the calling thread, as the error of a build of
// `what`, and clears the error. Succeeds when there is no error.
[[nodiscard]] std::expected<void, core::Error> CheckBuild(
    RTCDevice device, std::string_view what);

}  // namespace umbra::base::bridge::embree

UMBRA_ASSUME_NONNULL_END
