// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Open Image Denoise (OIDN), which umbra::coordinator::image
// denoises through. The bridge owns OIDN's devices, buffers and filters through
// `owners.h`. OIDN's own output is off, so the bridge returns OIDN's errors
// and never prints them. include/umbra/coordinator/image/denoiser.h says what
// denoising is, and why umbra's denoiser runs as it does.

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
