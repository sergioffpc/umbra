// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to Embree, the library with which umbra's CPU devices trace rays.
// Tracing a ray means finding the first surface that it meets.
//
// What Embree does. A scene has millions of triangles, and testing each ray
// against each of them would take far too long. Embree builds an acceleration
// structure over them, a tree of boxes (a bounding volume hierarchy, or BVH).
// It works on several rays at once with the CPU's SIMD instructions. A ray that
// misses a box cannot meet anything inside it, so it skips the whole box. See
// include/umbra/device/memory/accel_update.h for these trees, and
// src/device/cpu/trace.h for how a CPU device builds them and traces a ray.
//
// What the bridge adds. Embree is a C library, and most of it needs no bridge.
// The CPU device calls it directly
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md). The bridge does
// what would be work in each place:
// - this file creates the Embree device, the object through which a process
//   uses Embree, and sends its errors to umbra's log as the embree component;
// - include/umbra/base/bridge/embree/owners.h releases Embree's objects;
// - include/umbra/base/bridge/embree/errors.h turns Embree's errors into
//   umbra's;
// - include/umbra/base/bridge/embree/conversions.h converts between Embree's
//   types and umbra's;
// - include/umbra/base/bridge/embree/nonblocking.h says which of Embree's
//   functions never make a thread wait.
//
// The process has one Embree device. Embree runs its work on oneTBB, the thread
// pool that all of umbra shares.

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

// The ISA Embree chose for the process's Embree device. An ISA is a set of
// instructions that a processor runs. The wider registers it has, the more rays
// Embree traces at once, as a packet (src/device/cpu/trace.h).
// - On amd64: "AVX-512" for 16 rays in 512-bit registers, or "AVX2" for 8 rays
//   in 256-bit ones. umbra builds Embree for these two ISAs.
// - On arm64: "2xNEON", the one ISA umbra builds Embree for there. NEON's
//   registers have 128 bits, so Embree runs 8 rays in pairs of them. It uses
//   its code for AVX2, which avx2neon translates.
// - Before Initialize: "none".
[[nodiscard]] std::string_view NativeIsa();

}  // namespace umbra::base::bridge::embree

UMBRA_ASSUME_NONNULL_END
