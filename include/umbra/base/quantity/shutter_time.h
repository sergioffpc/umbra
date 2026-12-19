// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The two times of a frame the devices' code holds: a fraction of the
// shutter and an offset in frames
// (docs/adr/0069-quantities-carry-their-unit.md, rule 6). This file owns
// both types.
//
// A frame integrates the light of an interval of time, its shutter
// (include/umbra/contract/product/frame_parameters.h). Two numbers say when
// something happens within it:
//
// - A FrameOffset counts frames from the frame's own instant. USD authors
//   a shutter this way: an open of -0.25 is a quarter of a frame before the
//   frame. Hydra samples a moving prim at such offsets.
// - A ShutterFraction says how far through the shutter an instant lies. It
//   is 0 when the shutter opens and 1 when it closes. A ray is cast at one,
//   and Embree and OptiX interpolate motion by it.
//
// Both are small numbers near 0. One taken for the other still compiles as
// a raw float, and blurs the image at the wrong instants. As types, they do
// not mix:
//
//   FrameOffset open(-0.25);
//   FrameOffset close(0.25);
//   close - open                 // a span of frames: 0.5
//   ShutterFraction time(0.5F);  // halfway through the shutter
//   open + time                  // does not compile
//
// The two convert in one place only, the camera's frame time
// (src/render/backend/camera/camera_rays.cc). It places the frame's own
// instant within its shutter.
//
// A ShutterFraction holds a float that lies within [0, 1] by invariant. The
// constructor asserts the invariant
// (docs/adr/0059-invariants-no-type-expresses-are-asserted.md). A NaN, or a
// number outside [0, 1], aborts a debug build.
//
// Both types are single-source (include/umbra/base/core/single_source.h),
// and each is laid out as its number.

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
