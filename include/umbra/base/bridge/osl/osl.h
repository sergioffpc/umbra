// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OSL, the Open Shading Language. OSL's shading systems
// report to umbra's log as the osl component. The bridge also measures the
// widest batch of shading points the CPU allows. Nothing in umbra compiles
// or runs a shader.
//
// An OSL shader computes a closure at a shading point, rather than a color.
// A closure is a weighted sum of BSDFs and emission, named symbolically.
// The renderer evaluates and samples it (see
// include/umbra/render/frontend/delegate/material.h). A shading system compiles
// shader groups to machine code through LLVM. It may run them in batches of
// shading points. One call then shades several points at once, one per lane of
// the CPU's SIMD registers.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::osl {

// Initializes OSL for the process. It creates the error handler that routes
// the messages of OSL's shading systems into umbra's log. The handler is
// verbose when the osl component logs at debug. Then it logs OSL's version
// at debug. Call it once at startup, after diagnostic::SetLogSink. It cannot
// fail. The result keeps the signature that every bridge's Initialize
// shares.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The widest batch of shading points OSL can shade on this CPU, with fused
// multiply-add:
// - 16 lanes, with AVX-512;
// - 8 lanes, with AVX2;
// - 0, when OSL shades only one point at a time.
// On arm64 it is always 0, since OSL has no batched shading there. The
// bridge measures it once, by configuring a shading system, and remembers
// it.
[[nodiscard]] int BatchWidth();

}  // namespace umbra::base::bridge::osl

UMBRA_ASSUME_NONNULL_END
