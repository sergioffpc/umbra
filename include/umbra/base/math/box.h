// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Boxes with their sides along the axes. This file owns what a box is.
//
// What a box is for. Testing whether a ray meets a mesh of a million triangles
// is slow. Testing whether it meets a box is quick. So umbra keeps a box around
// each piece of geometry. A ray that misses the box misses all that is in it.
// An acceleration structure is built of such boxes
// (include/umbra/device/memory/accel_update.h).
//
// What a box is. Each side of a box runs along an axis of its coordinate space
// (include/umbra/base/math/spaces.h). Such a box is called axis-aligned. It
// takes only two points to say where it is: min, the corner with the least
// coordinates, and max, the corner with the greatest. In two dimensions:
//
//      y
//      ▲
//      │     ┌───────────────● max
//      │     │               │
//      │     │    ● inside   │   ● outside: its x is above max's
//      │     │               │
//      │ min ●───────────────┘
//      └───────────────────────────────▶ x
//
// A point is in the box when each of its coordinates lies between those of the
// two corners:
//
//   min ≤ p ≤ max, axis by axis
//
// For example, the box from (0, 0, 0) to (1, 2, 3) holds the point (½, 1, 3).
// It does not hold (2, 0, 0), whose x is above 1.
//
// Building one. A box starts out empty and grows to hold one point after
// another. The empty box holds no point. Its min is above its max: min is the
// largest finite number on each axis, and max is the lowest. The first point is
// below that min and above that max, so both corners move to it, and the box
// holds that one point.
//
// A box that turns. A box belongs to the space of its corners. In a space whose
// axes are turned, its sides no longer run along the axes, so it is no
// axis-aligned box there. A transform gives the box that holds it instead,
// which is larger:
//
//         ┌─────╱╲─────┐
//         │   ╱    ╲   │   inside: the box, turned
//         │ ╱        ╲ │   outside: the box that holds it
//         │ ╲        ╱ │
//         │   ╲    ╱   │
//         └─────╲╱─────┘
//
// See Transform's image of a box (include/umbra/base/math/transform.h).
//
// In the code. A box is typed by its space and its scalar, as points are. It
// holds the numbers of Imath's Box3, and forwards to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). It is single-source
// (include/umbra/base/core/single_source.h), and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <Imath/ImathBox.h>
#include <Imath/ImathBoxAlgo.h>
#include <Imath/ImathVec.h>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// An axis-aligned box of `Space`, in meters, of scalar T.
template <typename Space, typename T>
class Box {
 public:
  // The empty box, which holds no point (see the file's description).
  UMBRA_HOST_DEVICE constexpr Box()
      : Box(imath_internal::FromImath<Point<Space, T>>(
                Imath::Vec3<T>(Imath::Vec3<T>::baseTypeMax())),
            imath_internal::FromImath<Point<Space, T>>(
                Imath::Vec3<T>(Imath::Vec3<T>::baseTypeLowest()))) {}
  // The box from `min_corner` to `max_corner`, its opposite corners.
  // `min_corner` is not above `max_corner` on any axis.
  UMBRA_HOST_DEVICE constexpr Box(const Point<Space, T>& min_corner,
                                  const Point<Space, T>& max_corner)
      : min_(min_corner), max_(max_corner) {}

  // Its corner of the least coordinates.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr const Point<Space, T>& Min() const {
    return min_;
  }
  // Its corner of the greatest coordinates.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr const Point<Space, T>& Max() const {
    return max_;
  }

  // Grows the box, as little as it must, to hold `point`, by Imath's
  // extendBy.
  UMBRA_HOST_DEVICE constexpr void ExtendBy(const Point<Space, T>& point)
      UMBRA_NONBLOCKING {
    Imath::Box<Imath::Vec3<T>> box = ToImath();
    box.extendBy(imath_internal::ToImath(point));
    *this = FromImath(box);
  }

  // Whether the two are the same box, corner for corner.
  friend constexpr bool operator==(const Box&, const Box&) = default;

 private:
  friend struct imath_internal::Access;

  // The box that `box` is.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Box FromImath(
      const Imath::Box<Imath::Vec3<T>>& box) {
    return {
        imath_internal::FromImath<Point<Space, T>>(box.min),
        imath_internal::FromImath<Point<Space, T>>(box.max),
    };
  }
  // Its corners, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Box<Imath::Vec3<T>> ToImath()
      const {
    return {imath_internal::ToImath(min_), imath_internal::ToImath(max_)};
  }

  // Its two corners, as Imath's Box3 lays them out.
  Point<Space, T> min_;
  // See min_.
  Point<Space, T> max_;
};

// The boxes in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename Space>
using Boxf = Box<Space, float>;
// See Boxf.
template <typename Space>
using Boxd = Box<Space, double>;

// The point of `box` closest to `point`, by Imath's closestPointInBox. When
// the box holds `point`, it is `point` itself. Otherwise it is `point` with
// each coordinate clamped to the box's, axis by axis.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<Space, T> ClosestPoint(
    const Box<Space, T>& box, const Point<Space, T>& point) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Point<Space, T>>(Imath::closestPointInBox(
      imath_internal::ToImath(point), imath_internal::ToImath(box)));
}

static_assert(values_internal::kLaysOutAs<Boxf<World>, Imath::Box3f>);
static_assert(values_internal::kLaysOutAs<Boxd<World>, Imath::Box3d>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
