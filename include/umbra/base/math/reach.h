// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a ray starts when it leaves a surface, so that it does not meet that
// same surface again. The file is single-source, and runs on the hot path
// without allocating (docs/adr/0003-no-allocations-on-the-hot-path.md). This
// file owns the theory of self-intersection. Code that traces a ray from a
// surface, or to one, points here.
//
// The trouble. A ray meets a surface at a point, and the point is computed in
// floats. Rounding leaves the point near the surface, on one side or the
// other, and rarely on it. A second ray starts there, to see whether a light
// is in shadow. When the point lies just behind the surface, that ray meets
// the surface at once, and the light counts as blocked. The image then shows
// black specks, called shadow acne.
//
// Why no constant works. A common answer starts the ray a fixed distance away,
// say 10⁻⁴ m. But the error grows with the numbers. A float holds 24
// significant bits, so it rounds a number by a fraction of it, at most
// ε = 2⁻²³. One meter from the origin that is 10⁻⁷ m. A thousand kilometers
// from it, that is 0.1 m. Too small a constant leaves acne far from the
// origin. Too large a constant lets light leak under small objects.
//
// The offset umbra uses is a bound on the error itself. It is built in two
// steps.
//
// 1. How large are the numbers that placed the point? The ray's origin o and
//    the step t·d count. So do the products of the instance's transform, p·A,
//    and its translation. They count even when they cancel. Take an object
//    modeled 1 km from its own origin, and moved back. It rounds as a point
//    1 km away does. The sum of their absolute values, along each axis, is
//    a Reach, r.
// 2. How much error do they make? Each operation rounds by about ε/2 of its
//    result. A few dozen operations stand between a triangle's vertices and
//    the point. Their errors have either sign, and few are as large as they
//    can be. The bound umbra takes is kRoundings · ε · r, along each axis.
//
// Only the error across the surface matters, along its normal n. A point that
// slides along the surface stays on it. So the ray starts
//
//   Σᵢ |nᵢ| · kRoundings · ε · rᵢ
//
// away along n, on the side the ray leaves to. For a point whose numbers add
// up to 1 m along n, that is 2 µm. A floor at y = 0 that is 100 km wide gets no
// offset from its width, since its normal has no x and no z.
//
// A shadow ray ends on a light, which is a surface too. So both of its ends
// are moved this way.
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering:
//   From Theory to Implementation", 4th edition, MIT Press, 2023. Section
//   6.8, "Managing Rounding Error": the bound through a transform, and its
//   part along the normal.
// - Carsten Wächter and Nikolaus Binder, "A Fast and Robust Method for
//   Avoiding Self-Intersection", Ray Tracing Gems, Apress, 2019. Chapter 6:
//   why no constant offset is right.

#pragma once

#include <cmath>
#include <cstddef>
#include <limits>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// How large the numbers are that place a point in the world, in meters along
// each axis. It is a sum of absolute values, so it is never negative. A
// default one is 0, the sum of no numbers.
class Reach {
 public:
  constexpr Reach() = default;
  // The reach of the coordinates of `point` alone.
  UMBRA_HOST_DEVICE explicit Reach(const Pointf<World>& point) UMBRA_NONBLOCKING
      : x_(std::fabs(point.x())),
        y_(std::fabs(point.y())),
        z_(std::fabs(point.z())) {}

  // Along each axis, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::Meters<float> x() const {
    return x_;
  }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::Meters<float> y() const {
    return y_;
  }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::Meters<float> z() const {
    return z_;
  }

  // The reach of a point both sets of numbers place: their sum.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Reach operator+(
      const Reach& lhs, const Reach& rhs) UMBRA_NONBLOCKING {
    return {lhs.x_ + rhs.x_, lhs.y_ + rhs.y_, lhs.z_ + rhs.z_};
  }
  // The larger of the two along each axis: the reach of a point that either
  // set of numbers places.
  UMBRA_HOST_DEVICE [[nodiscard]] friend Reach Larger(
      const Reach& lhs, const Reach& rhs) UMBRA_NONBLOCKING {
    const auto larger = [](quantity::Meters<float> one,
                           quantity::Meters<float> other) UMBRA_NONBLOCKING {
      return quantity::Meters<float>(std::fmax(one.Value(), other.Value()));
    };
    return {larger(lhs.x_, rhs.x_), larger(lhs.y_, rhs.y_),
            larger(lhs.z_, rhs.z_)};
  }

 private:
  template <typename Space, typename T>
  UMBRA_HOST_DEVICE friend Reach ReachOf(
      const Boxf<Space>& box,
      const Transform<Space, World, T>& to_world) UMBRA_NONBLOCKING;

  // A reach of `x_size`, `y_size` and `z_size`, none negative.
  UMBRA_HOST_DEVICE constexpr Reach(
      quantity::Meters<float> x_size, quantity::Meters<float> y_size,
      quantity::Meters<float> z_size) UMBRA_NONBLOCKING : x_(x_size),
                                                          y_(y_size),
                                                          z_(z_size) {}

  // See x().
  quantity::Meters<float> x_{0.0F};
  // See x_.
  quantity::Meters<float> y_{0.0F};
  // See x_.
  quantity::Meters<float> z_{0.0F};
};

// The reach of every point of `box`, placed in the world by `to_world`. It
// adds up the absolute values of the products of the transform. So numbers
// that cancel still count. A CPU device runs it as it commits its instances.
// A GPU device runs it where a ray meets an instance, with the instance's
// transform at the ray's time.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] Reach ReachOf(
    const Boxf<Space>& box,
    const Transform<Space, World, T>& to_world) UMBRA_NONBLOCKING {
  const auto farthest = [](float low, float high) {
    return std::fmax(std::fabs(low), std::fabs(high));
  };
  const float x_far = farthest(box.Min().x(), box.Max().x());
  const float y_far = farthest(box.Min().y(), box.Max().y());
  const float z_far = farthest(box.Min().z(), box.Max().z());
  const std::span<const T, 16> rows(to_world.Rows());
  // The sizes of column `axis`: the numbers that add up to one coordinate.
  // Device code has no at(). The indices stay below 16.
  const auto along = [&](std::size_t axis) {
    const auto size = [&](std::size_t row) {
      return std::fabs(
          static_cast<float>(rows.subspan((row * 4) + axis, 1).front()));
    };
    return quantity::Meters<float>((x_far * size(0)) + (y_far * size(1)) +
                                   (z_far * size(2)) + size(3));
  };
  return {along(0), along(1), along(2)};
}

// How many roundings, of ε each, the offset allows for. The point o + t·d
// takes a few. Carrying the ray into an object's space takes about a dozen,
// and the test of a triangle there as many again. Their signs differ, so they
// partly cancel.
inline constexpr float kRoundings = 16.0F;

// `point`, moved off its surface along `normal`, the surface's normal there.
// A ray that leaves to that side starts here, and a ray that arrives from
// that side ends here. The distance bounds the rounding of the numbers that
// placed the point, whose size is `reach`.
UMBRA_HOST_DEVICE [[nodiscard]] inline Pointf<World> OffSurface(
    const Pointf<World>& point, const Normalf<World>& normal,
    const Reach& reach) UMBRA_NONBLOCKING {
  const Vectorf<World> unit = normal.AsVector();
  const quantity::Meters<float> across = (std::fabs(unit.x()) * reach.x()) +
                                         (std::fabs(unit.y()) * reach.y()) +
                                         (std::fabs(unit.z()) * reach.z());
  constexpr float kBound = kRoundings * std::numeric_limits<float>::epsilon();
  return point + ((kBound * across) * Directionf<World>::FromUnit(unit));
}

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
