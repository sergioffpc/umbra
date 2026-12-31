// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a ray starts when it leaves a surface, so that it does not meet that
// same surface again. This file owns what self-intersection is, and what a
// point's reach is. Code that traces a ray from a surface, or to one, points
// here.
//
// The problem. A ray meets a surface at a point. A second ray leaves from that
// point toward a light, to see whether anything stands in between. The point is
// computed in floats, which round, so it is seldom exactly on the surface. It
// lies a tiny bit to one side or the other. When it lies behind, the second ray
// crosses the surface as soon as it starts:
//
//               ▲ to the light
//               │
//               │
//   ────────────┼────────────  the surface: the ray meets it, and stops
//               │
//               ●  the computed point, a little behind
//
// The ray has met the surface it leaves. This is self-intersection. The light
// then counts as blocked, although nothing blocks it. It happens at some pixels
// and not at others, so the image shows black specks, which are called shadow
// acne.
//
// The solution. Move the start off the surface, along the normal
// (include/umbra/base/math/values.h), to the side that the ray leaves to:
//
//               ▲ to the light
//               │
//               ●  the start, moved off the surface
//   ────────────┼────────────  the surface
//               ·
//               ○  the computed point
//
// How far to move it is the question that this file answers.
//
// Why no fixed distance works. A float keeps about 7 digits of a number,
// however large the number is (include/umbra/base/thread/floating_point.h). So
// its error grows with the number. It is at most the number times ε = 2⁻²³,
// about a ten-millionth:
//
//   1 m from the origin          an error of up to about 10⁻⁷ m
//   1000 km from the origin      an error of up to about 0.1 m
//
// A fixed distance of 10⁻⁴ m is too small for the second, and acne appears. One
// of 0.1 m is too large for the first: the ray starts beyond small things
// nearby, and light leaks under them.
//
// So umbra works out how large the error can be at each point, in two steps.
//
// 1. How large are the numbers that placed the point? The error depends on the
//    numbers that were added up on the way, and not only on the result. Take an
//    object modeled 1000 m from its own origin, and moved back by 1000 m. It
//    ends up near 0, but it was rounded as a thing at 1000 m is. So the signs
//    are dropped: 1000 and −1000 count as 2000, not as 0. The sum of all these
//    sizes, along each axis, is the point's Reach, r. It takes in:
//    - the coordinates of the object times the numbers of the object's
//      transform, and the transform's translation
//      (include/umbra/base/math/transform.h);
//    - the origin of the ray that found the point, and the step from there to
//      the point.
// 2. How much error do they make? Each operation rounds by about ε/2 of its
//    result. A few dozen operations stand between a triangle's corners and the
//    point. Some errors go one way and some the other, and few are as large as
//    they can be. umbra takes kRoundings · ε · r as the bound, along each axis.
//
// Only the error across the surface matters. A point that slides along the
// surface is still on it. The normal n has three numbers, and they say how much
// of each axis lies across the surface. So each axis counts by the size of its
// number in n:
//
//   distance = kRoundings · ε · (|n_x|·r_x + |n_y|·r_y + |n_z|·r_z)
//
// For example, for a reach of 1 m along n, the distance is 2 µm. A floor that
// is 100 km wide and lies at y = 0 gets no distance from its width: its normal
// is (0, 1, 0), which has no x and no z.
//
// A ray toward a light ends on the light, which is a surface too. So both of
// its ends are moved this way.
//
// The two devices. The ray that leaves the surface is tested against the
// surfaces again, and that test rounds too, each device's in its own way. So
// each device finds where its rays start
// (include/umbra/render/backend/integrator/surface_met.h):
//
// - A CPU tests a triangle in software, with Embree. The bound above covers
//   its rounding: a ray does not meet the surface it leaves, at scales from a
//   millimeter to a planet (tests/device/cpu/cpu_device_test.cc).
// - A GPU tests a triangle in its ray tracing hardware, whose rounding grows
//   with the size of the triangle, along every axis. The bound above does not
//   cover it. A camera 5 cm above a floor at y = 0 sees it at grazing angles,
//   and with the bound above the rays that bounce off the floor meet it again
//   this often:
//
//     the floor                                       bounces met again
//     2 triangles, 20 m wide in all                   3296 of 11273
//     2 triangles, 200 m wide in all                  6579 of 14388
//     800 triangles 0.5 m wide, 20 m wide in all      0 of 8177
//     the same, modeled 100 km away and moved back    0 of 8177
//
//   The floor's numbers along y are 0 in every case, so the bound moves a
//   bounce only about 2·10⁻⁷ m off it. Only the size of the triangles tells
//   the cases apart. NVIDIA's OptiX Toolkit bounds the hardware's rounding: it
//   adds, to every axis, ε times the sum of the triangle's edges along its
//   longest axis, and rounds each start away from the triangle
//   (src/device/gpu/backend/wavefront.cu). A GPU device takes its starts on a
//   triangle from it
//   (docs/adr/0091-nvidias-libraries-are-used-where-they-exist.md). A bounce
//   then starts about 5 µm off the floor of 20 m triangles, and none meets the
//   floor again.
// - Both devices test the lights' shapes in software, so the bound above
//   suits those on both.
//
// The file is single-source (include/umbra/base/core/single_source.h), and runs
// on the hot path without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering:
//   From Theory to Implementation", 4th edition, MIT Press, 2023. Section 6.8,
//   "Managing Rounding Error": the bound through a transform, and its part
//   along the normal.
// - Carsten Wächter and Nikolaus Binder, "A Fast and Robust Method for Avoiding
//   Self-Intersection", Ray Tracing Gems, Apress, 2019. Chapter 6: why no
//   constant offset is right.
// - NVIDIA, OptiX Toolkit, ShaderUtil, "Self-intersection avoidance"
//   (https://github.com/NVIDIA/optix-toolkit): the bound of the hardware's
//   triangle test, and the starts on a GPU.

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

// A reach that covers every point of `box`, placed in the world by `to_world`.
// Along each axis it adds up the sizes of the numbers that the transform adds:
// the box's farthest coordinates times the transform's numbers, and the
// translation. The signs are dropped, so numbers that cancel still count.
//
// A CPU device runs it as it commits its instances. A GPU device runs it where
// a ray meets a light's shape, with the light's transform at the ray's time.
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
  // The numbers of column `axis`, without their signs. They are the ones that
  // one coordinate of a point's image is added up from.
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

// How many roundings, of ε each, the offset allows for. Computing the point
// o + t·d takes a few. Carrying the ray into an object's space takes about a
// dozen, and testing a triangle there as many again. Their signs differ, so
// they partly cancel.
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
