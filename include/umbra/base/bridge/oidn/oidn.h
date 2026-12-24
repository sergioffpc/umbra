// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Open Image Denoise (OIDN), the library that removes the noise
// from umbra's images. include/umbra/coordinator/image/denoiser.h says what
// noise and denoising are, and is the code that uses this bridge.
//
// What the bridge adds. OIDN is a C library: it hands out handles that someone
// has to release, and records its errors for someone to ask for. The bridge
// owns the handles, returns the errors, and keeps OIDN from printing anything
// (include/umbra/base/bridge/oidn/owners.h). This file sets the library up.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oidn {

// Initializes Open Image Denoise for the process: it logs OIDN's version at
// debug. Call it once at startup, after diagnostic::SetLogSink. It creates no
// OIDN device. umbra::coordinator::image creates one only for a render product
// that holds the denoised color. It cannot fail. The result keeps the signature
// that every bridge's Initialize shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::oidn

UMBRA_ASSUME_NONNULL_END
