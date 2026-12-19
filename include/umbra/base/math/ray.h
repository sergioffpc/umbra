// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far along a ray a point lies: the ray's parameter t, and the distance
// in meters it stands for. This file owns what a ray's parameter is, and
// when it is a distance. The file is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A ray is the half-line
//
//   r(t) = o + t·d
//
// with o its origin and d its direction. t counts lengths of d. So r(1) is
// o + d, at |d| meters from o. For example, with |d| = 2 m, r(3) lies 6 m
// from o. t is a distance in meters only when d has unit length. The type
// of d says whether it does. A Direction has unit length. A
// Vector may have any length. So a RayParameter is a type of its own,
// and no length in meters mixes with it. DistanceAlong turns a parameter
// into Meters, and takes only a Direction.
//
// umbra needs both kinds of ray:
//
// - A camera ray has a Direction in the world. The distance to its first
//   hit is a pixel's depth.
// - The same ray, carried into the space of an instance, has a Vector. Its
//   origin is o' = M⁻¹(o), and its direction d' = M⁻¹(d). M may scale, and
//   nothing normalizes d' again. An affine map keeps ratios along a line. So
//   the hit at t in the instance's space is the hit at the same t in the
//   world. A traversal compares hits of instances of any scale by their t
//   alone, and never converts a distance (include/umbra/base/math/transform.h).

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
