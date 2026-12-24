// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The two times of a frame that the devices' code works with: a frame offset
// and a shutter fraction (docs/adr/0069-quantities-carry-their-unit.md, rule
// 6). This file owns both types.
//
// Times within a frame. A camera takes a picture while its shutter is open.
// What moves in that time leaves a blur. umbra renders the blur the same way: a
// frame has a shutter, an interval of time
// (include/umbra/contract/product/frame_parameters.h). Each ray of light is
// cast at some instant within it, and meets the scene as it is at that instant.
//
// Two ways to name an instant. Each suits one use:
//
// - A frame offset counts from the frame itself, in frames. The frame is at 0,
//   and the next frame at 1. A scene file gives the shutter this way: open at
//   -0.25 means a quarter of a frame before the frame. Hydra, which hands the
//   scene to umbra, samples a moving thing at such offsets.
// - A shutter fraction says how far through the shutter an instant lies. It is
//   0 when the shutter opens and 1 when it closes, however long that takes.
//   Each ray has one. Embree and OptiX, the libraries that find what a ray
//   hits, use it to place what moves.
//
// For a shutter from -0.25 to 0.25, the two name the same instants so:
//
//   frame offset     -0.25    0    0.25                1
//                   ───┼──────┼──────┼─────────────────┼───▶ time
//                    opens  frame  closes          next frame
//   shutter fraction   0     0.5     1
//
// The problem. Both are small numbers near 0. As plain numbers, one taken for
// the other compiles, and blurs the image at the wrong instants. As types, they
// do not mix:
//
//   FrameOffset open(-0.25);
//   FrameOffset close(0.25);
//   close - open                 // a span of frames: 0.5
//   ShutterFraction time(0.5F);  // halfway through the shutter
//   open + time                  // does not compile
//
// One place turns an offset into a fraction: the camera's frame time, which
// says where in the shutter the frame itself lies
// (src/render/backend/camera/camera_rays.cc).
//
// The range. A shutter fraction is always within [0, 1], since no ray is cast
// while the shutter is closed. The constructor asserts it: a debug build aborts
// at a number outside [0, 1], or at a NaN
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md).
//
// Both types are single-source, one source that CPUs and GPUs both run
// (include/umbra/base/core/single_source.h). Each is laid out in memory as its
// number.

#pragma once

#include <compare>
#include <string_view>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Frames are the unit of a time relative to a frame's own instant. One
// frame is the step from a frame to the next.
struct FrameStep {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "frames";
};

// A time in frames, relative to a frame's own instant. A negative offset
// lies before the frame. Two offsets subtract into the span between them,
// also in frames.
using FrameOffset = Quantity<FrameStep, double>;

// How far through the shutter an instant lies, within [0, 1]: 0 when the
// shutter opens, 1 when it closes. A default one is the shutter's open.
class ShutterFraction {
 public:
  constexpr ShutterFraction() = default;

  // The instant `value` of the way through the shutter, within [0, 1]. A
  // debug build aborts otherwise. A Release build compiles the check out,
  // so a ray of the hot path pays nothing for it
  // (docs/adr/0003-no-allocations-on-the-hot-path.md).
  UMBRA_HOST_DEVICE constexpr explicit ShutterFraction(float value)
      : value_(value) {
    // A shutter fraction is laid out as its float, so a GPU reads it as
    // the host wrote it.
    static_assert(sizeof(ShutterFraction) == sizeof(float));
    static_assert(std::is_trivially_copyable_v<ShutterFraction>);
    UMBRA_EXPECTS(value >= 0.0F && value <= 1.0F,
                  "a ray is cast while the shutter is open, within [0, 1]");
  }

  // The raw fraction. Embree and OptiX take it at their calls. The code
  // that interpolates motion samples reads it too.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr float Value() const {
    return value_;
  }

  // Two shutter fractions are equal when they are the same instant.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr bool operator==(
      ShutterFraction lhs, ShutterFraction rhs) = default;

  // Shutter fractions order as time does, from the open to the close.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr auto operator<=>(
      ShutterFraction lhs, ShutterFraction rhs) = default;

 private:
  // The fraction, within [0, 1].
  float value_{};
};

}  // namespace umbra::base::quantity

UMBRA_ASSUME_NONNULL_END
