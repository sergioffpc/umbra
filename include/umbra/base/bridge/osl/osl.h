// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OSL, the Open Shading Language. A shader is a small program
// that says how a surface looks at one point of it, and OSL is a language for
// writing shaders. Nothing in umbra compiles or runs a shader. The bridge sends
// the messages of OSL to umbra's log, as the osl component. It also measures
// how many points OSL can shade at once on this CPU. Every release then builds,
// links and starts the library.
//
// What a shader computes. An OSL shader does not give a color. It gives a
// closure: a description of how the surface scatters light, which the renderer
// then works with (see include/umbra/render/frontend/delegate/material.h).
//
// Batches. A shading system is the part of OSL that compiles shaders to machine
// code, through LLVM, and runs them. A modern CPU core has wide registers, and
// one instruction works on every number in a register at once. The place of one
// number is a lane. So a shading system can run a shader for a batch of points
// in one call, one point per lane:
//
//   lane          0     1     2     3     4     5     6     7
//   register   │ p₀  │ p₁  │ p₂  │ p₃  │ p₄  │ p₅  │ p₆  │ p₇  │
//
// The number of lanes depends on the CPU: 16 with the instructions named
// AVX-512, and 8 with AVX2.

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

// The widest batch of points that OSL can shade in one call on this CPU:
// - 16, with AVX-512;
// - 8, with AVX2;
// - 0, when OSL shades only one point at a time. The batches use fused
//   multiply-add, a multiplication and an addition in one instruction. On arm64
//   the width is always 0, since OSL has no batched shading there. The bridge
//   measures the width once, by configuring a shading system, and remembers it.
[[nodiscard]] int BatchWidth();

}  // namespace umbra::base::bridge::osl

UMBRA_ASSUME_NONNULL_END
