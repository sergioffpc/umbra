// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Open Image Denoise (OIDN), which umbra::render denoises
// through. The bridge owns OIDN's devices, buffers and filters through
// `owners.h`. OIDN's own output is off, so the bridge returns OIDN's errors
// and never prints them. include/umbra/render/denoiser.h says what
// denoising is, and why umbra's denoiser runs as it does.

#pragma once

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::oidn {

// Initializes Open Image Denoise for the process: it logs OIDN's version at
// debug. Call it once at startup, after core::SetLogSink. It creates no
// OIDN device. umbra::render creates one only for a render product that
// holds the denoised color. It cannot fail. The result keeps the signature
// that every bridge's Initialize shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::ext::oidn

UMBRA_ASSUME_NONNULL_END
