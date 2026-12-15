// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far along a ray a point lies: the ray's parameter t, and the distance
// in meters it stands for. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what a
// ray's parameter is, and when it is a distance.
//
// A ray is the half-line r(t) = o + t·d, with o its origin and d its
// direction. t counts lengths of d: r(1) is o + d, at |d| meters from o. So
// t is a distance in meters only when d is of unit length, which its type
// says: a math::Direction is, and a math::Vector, of any length, need not
// be. A RayParameter is therefore a type of its own, which no length in
// meters mixes with, and DistanceAlong, which turns it into Meters, takes a
// Direction only.
//
// Both kinds of ray are needed. A camera ray has a Direction in the world,
// and its first hit's distance is a pixel's depth. The same ray carried into
// the space of an instance, o' = M⁻¹(o) and d' = M⁻¹(d), has a Vector: M may
// scale, and d' is not normalized again, because an affine map keeps ratios
// along a line. The hit at t in the instance's space is then the hit at the
// same t in the world, so that a traversal compares hits of instances of any
// scale by their t alone, and no distance is ever converted
// (include/umbra/math/transform.h).

#pragma once

#include <string_view>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/direction.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// What a ray's parameter counts: lengths of the ray's own direction, which
// is no unit of length, since each ray has its own.
struct RayStep {
  static constexpr core::UnitScaling kScaling = core::UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "|d|";
};

// t, where a point lies along a ray; negative behind its origin.
template <typename T>
using RayParameter = core::Quantity<RayStep, T>;

// t·d, the vector from a ray's origin to its point at `parameter`, the ray's
// `direction` being of any length.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    RayParameter<T> parameter,
    const Vector<Space, T>& direction) UMBRA_NONBLOCKING {
  return parameter.Value() * direction;
}

// The distance from a ray's origin to its point at `parameter`, in meters:
// t itself, because the ray's `direction` is of unit length.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr core::Meters<T> DistanceAlong(
    const Direction<Space, T>& /*direction*/,
    RayParameter<T> parameter) UMBRA_NONBLOCKING {
  return core::Meters<T>(parameter.Value());
}

// The parameter of the point at `distance` from the origin of a ray whose
// `direction` is of unit length: DistanceAlong's inverse.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr RayParameter<T> ParameterAt(
    const Direction<Space, T>& /*direction*/,
    core::Meters<T> distance) UMBRA_NONBLOCKING {
  return RayParameter<T>(distance.Value());
}

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
