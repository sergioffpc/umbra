// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Embree, umbra's CPU ray tracer. The process has one Embree
// device. It runs on the oneTBB pool, since Embree's tasking system is TBB.
// It reports its errors to umbra's log as the embree component.
//
// The CPU device builds its BVHs with the Embree device. It does so through
// owners.h, errors.h, conversions.h and nonblocking.h. For the rest, it calls
// Embree's API directly
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// A BVH (bounding volume hierarchy) is a tree of boxes over geometry. Through
// it, a ray finds what it hits without testing every primitive. Embree builds
// BVHs on the CPU over triangles, user primitives and instances. It traces
// rays through them with SIMD instructions. The CPU device traces two levels
// of them: a TLAS over the instances, and a BLAS per prototype or shaped
// light. See
// src/device/cpu/trace.h.

#pragma once

#include <expected>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::embree {

// Initializes Embree for the process. It creates the Embree device and routes
// the device's errors into umbra's log. It logs Embree's version at debug
// level. Call it once at startup, after diagnostic::SetLogSink and before any
// CPU device is made. A second call does nothing. Fails with kUnavailable when
// Embree cannot create its device, on an unsupported CPU for example.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The ISA Embree chose for the process's Embree device. The ISA is the set of
// instructions the processor runs. Embree's choice shows in the widest ray
// packet it handles natively.
// - On amd64: "AVX-512" for 16 rays in 512-bit registers, or "AVX2" for 8
//   rays in 256-bit ones. umbra builds Embree for these two ISAs.
// - On arm64: "2xNEON", the one ISA umbra builds Embree for there. It runs 8
//   rays in pairs of 128-bit NEON registers, Embree's AVX2 kernels through
//   avx2neon.
// - Before Initialize: "none".
[[nodiscard]] std::string_view NativeIsa();

}  // namespace umbra::base::bridge::embree

UMBRA_ASSUME_NONNULL_END
