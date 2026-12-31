// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far along a ray a point lies: the ray's parameter t, and the distance in
// meters that it stands for. This file owns what a ray and its parameter are,
// and when the parameter is a distance.
//
// Rays. A ray is a straight line that starts at a point and goes on in one
// direction. The renderer follows rays to find what light meets on its way. A
// ray has two parts: its origin o, which is a point, and its direction d, which
// is a vector (include/umbra/base/math/values.h).
//
// The parameter. Every point of the ray is reached in the same way: start at o,
// and make the move d some number of times. That number is the parameter t. It
// need not be whole. Here d is 2 m long:
//
//         o    d
//         ●━━━━━━━━━▶─────────┼─────────◆─────────▶
//   t =   0         1         2         3
//         0 m       2 m       4 m       6 m from o
//
// The point at t = 3 lies 6 m from o. So t counts lengths of d. It is a
// distance in meters only when d is 1 m long:
//
//   point at t = o + t·d
//
// The mistake this invites. A t of 3 and a distance of 3 m look alike, and as
// plain floats they would compare. For the ray above, they are two different
// points. So a RayParameter is a type of its own, and does not mix with meters.
// DistanceAlong turns a parameter into Meters. It takes only a Direction, the
// type of a vector whose length is 1.
//
// Why not every ray has a direction of length 1. umbra needs both kinds:
//
// - A camera's ray has a Direction in the world. Its t is a distance, and the
//   distance to its first hit is the depth of a pixel.
// - To test the ray against an object, a device carries it into the object's
//   own space (include/umbra/base/math/spaces.h). It applies the inverse of the
//   object's transform to o and to d. If the object is shown at twice its size,
//   the inverse halves d, which then has length ½.
//
// Nothing brings that d back to length 1, on purpose. Suppose the ray meets the
// object 6 m away, at t = 6. In the object's space everything is half as large,
// so the hit is 3 m away there. But d is ½ m long there, and 3 m is 6 times
// that, so t is 6 again. A transform keeps such proportions along a line
// (include/umbra/base/math/transform.h), so a hit has the same t in every
// space. A device can thus compare hits on objects of any scale by their t
// alone, and never converts a distance.
//
// The file is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// What a ray's parameter counts: lengths of the ray's own direction. That
// is no unit of length, since each ray has its own direction.
struct RayStep {
  static constexpr quantity::UnitScaling kScaling =
      quantity::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "|d|";
};

// t, where a point lies along a ray; negative behind its origin.
template <typename T>
using RayParameter = quantity::Quantity<RayStep, T>;

// t·d, the vector from a ray's origin to its point at `parameter`. The ray's
// `direction` may have any length.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    RayParameter<T> parameter,
    const Vector<Space, T>& direction) UMBRA_NONBLOCKING {
  return parameter.Value() * direction;
}

// The distance from a ray's origin to its point at `parameter`, in meters.
// It is t itself, because the ray's `direction` has unit length.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::Meters<T> DistanceAlong(
    const Direction<Space, T>& /*direction*/,
    RayParameter<T> parameter) UMBRA_NONBLOCKING {
  return quantity::Meters<T>(parameter.Value());
}

// The parameter of the point at `distance` from the origin of a ray whose
// `direction` has unit length. It is the inverse of DistanceAlong.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr RayParameter<T> ParameterAt(
    const Direction<Space, T>& /*direction*/,
    quantity::Meters<T> distance) UMBRA_NONBLOCKING {
  return RayParameter<T>(distance.Value());
}

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
