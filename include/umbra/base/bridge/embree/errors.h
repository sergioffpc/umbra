// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Embree's errors as umbra's. A build that fails is kUnavailable, with
// Embree's message. A build that runs out of memory is kResourceExhausted.
// That error has the device that builds sit out the rest of the run
// (include/umbra/device/pipeline/device.h).
//
// Embree's calls return no status. Each call records its error on the Embree
// device, per thread, where the error waits to be read. A build is a series
// of such calls: new scene, geometries, commit. The build checks the error
// once, at its end. See src/device/cpu/trace.h for what the CPU device
// builds.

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
