// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The input domains of umbra's math types, for the property tests
// (FUZZ_TEST, see tests/main.cc). A domain is the set of values that a
// property is stated over. FuzzTest draws the inputs it checks from the
// domain. This file defines each domain once, for every test that needs
// that kind of value.
//
// A domain holds its edge values. An edge value is an input where a helper
// built on floating-point arithmetic tends to fail. A random draw from
// about 2³⁰ floats almost never hits one. So a domain with edges draws an
// edge about half the time, through OneOf, and the rest of its range
// otherwise. The edges come from the sampler and the lens:
//
// - a uniform of exactly 0, or of the largest float below 1;
// - a coordinate of 0;
// - a direction along an axis.
//
// The transforms (include/umbra/base/math/transform.h) can all be undone. Each
// is built from a scale, a rotation and a translation that can be, and not
// picked from arbitrary matrices.
//
// The condition number. Arithmetic rounds, so a point that goes through a
// transform and back does not return exactly to where it was. How far off it
// may be depends on the transform. One that shrinks x to 1/8, stretches y to 8
// times its size and then turns adds small numbers to large ones. The small
// ones lose digits, and undoing the shrinking makes that loss larger. The
// condition number κ is the factor by which a round trip can make a rounding
// error larger. It is the most that the transform stretches anything, times the
// most that its inverse does. Here both are at most 8, since every scale lies
// between 1/8 and 8:
//
//   κ ≤ 8 × 8 = 64
//
// ConditionNumber measures the stretch in a way that is easier to compute, and
// that can give up to 3 times as much, so there κ ≤ 192. The properties state
// their tolerances in terms of κ.

#pragma once

#include <fuzztest/fuzztest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/rotation.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math::testing {

// The largest float below 1. It is the last value a uniform in [0, 1)
// takes.
inline constexpr float kBelowOne = 0x1.fffffep-1F;

// The largest magnitude of a coordinate that Coordinates draws, in meters.
// It spans a scene a kilometer across.
inline constexpr double kLargestCoordinate = 1000.0;

// The largest scale along an axis that InvertibleTransforms draws. The
// smallest is its reciprocal.
inline constexpr double kLargestScale = 8.0;

// A uniform in [0, 1), as the sampler draws it, with its edges 0 and
// kBelowOne.
fuzztest::Domain<float> Uniforms();

// A coordinate in meters, from −kLargestCoordinate to kLargestCoordinate.
// Its edges are 0, ±1 and the two ends.
fuzztest::Domain<double> Coordinates();

// A scale along one axis, from 1/kLargestScale to kLargestScale in
// magnitude. It has either sign, so a mirror is among them. Its edges are
// the two ends and 1, the identity's scale.
fuzztest::Domain<double> Scales();

// An angle of rotation, in radians, over a whole turn. Its edges are the
// quarter turns, whose sines and cosines are 0 and ±1.
fuzztest::Domain<quantity::Radians<double>> Angles();

// A vector of `Space`. Each coordinate is drawn from Coordinates.
template <typename Space, typename T = double>
fuzztest::Domain<Vector<Space, T>> Vectors() {
  return fuzztest::Map(
      [](double x, double y, double z) {
        return Vector<Space, T>(static_cast<T>(x), static_cast<T>(y),
                                static_cast<T>(z));
      },
      Coordinates(), Coordinates(), Coordinates());
}

// A point of `Space`, as far from the origin as a vector of Vectors.
template <typename Space, typename T = double>
fuzztest::Domain<Point<Space, T>> Points() {
  return fuzztest::Map(
      [](const Vector<Space, T>& offset) { return Point<Space, T>() + offset; },
      Vectors<Space, T>());
}

// A direction of `Space`. It is one of the six along an axis, or any
// other. Any other direction is normalized from a vector of Vectors whose
// length in T is not 0.
template <typename Space, typename T = double>
fuzztest::Domain<Direction<Space, T>> Directions() {
  using Unit = Direction<Space, T>;
  const auto axis = [](T x, T y, T z) {
    return Unit::FromUnit(Vector<Space, T>(x, y, z));
  };
  return fuzztest::OneOf(fuzztest::ElementOf<Unit>({
                             axis(T{1}, T{0}, T{0}),
                             axis(T{-1}, T{0}, T{0}),
                             axis(T{0}, T{1}, T{0}),
                             axis(T{0}, T{-1}, T{0}),
                             axis(T{0}, T{0}, T{1}),
                             axis(T{0}, T{0}, T{-1}),
                         }),
                         fuzztest::Map(
                             [](const Vector<Space, T>& vector) {
                               return Normalized(vector).direction;
                             },
                             fuzztest::Filter(
                                 [](const Vector<Space, T>& vector) {
                                   return Length(vector) > T{0};
                                 },
                                 Vectors<Space, T>())));
}

// An invertible affine transform from `From` to `To`. It applies three
// steps, for row vectors:
//
// 1. A scale along each axis, drawn from Scales.
// 2. A rotation by an angle from Angles, about a direction from Directions.
// 3. A translation by coordinates from Coordinates.
//
// Its condition number (see the file's description) is at most kLargestScale²,
// the ratio of the largest scale to the smallest. That measures a stretch by
// lengths, which a rotation leaves alone. ConditionNumber measures it by
// coordinates, where a rotation counts for up to √3. It counts in the transform
// and in its inverse, so there the bound is 3 · kLargestScale².
template <typename From, typename To, typename T = double>
fuzztest::Domain<Transform<From, To, T>> InvertibleTransforms() {
  return fuzztest::Map(
      [](double scale_x, double scale_y, double scale_z,
         const Direction<From, double>& axis, quantity::Radians<double> angle,
         const Point<To, double>& offset) {
        const auto scale =
            Transform<From, From, double>::Scaling(scale_x, scale_y, scale_z);
        const Transform<From, To, double> rotation =
            Rotation<From, To, double>::AboutAxis(axis, angle).AsTransform();
        const auto translation = Transform<To, To, double>::Translation(
            offset.x(), offset.y(), offset.z());
        return Transform<From, To, T>(scale * rotation * translation);
      },
      Scales(), Scales(), Scales(), Directions<From>(), Angles(), Points<To>());
}

// The largest magnitude among the coordinates of `point`. It sets the
// scale of the rounding errors of arithmetic that passes through `point`.
template <typename Space, typename T>
T LargestCoordinate(const Point<Space, T>& point) {
  return std::max(
      {std::fabs(point.x()), std::fabs(point.y()), std::fabs(point.z())});
}

// The condition number of the linear part A of `transform`. It is the
// factor by which a round trip through `transform` and back can magnify
// rounding errors:
//
//   κ = ‖A‖ ‖A⁻¹‖
//
// ‖A‖, the norm of A, says how much A can stretch: the most that it can
// multiply a vector's largest coordinate by. To find it, add up the numbers of
// each column of A without their signs, and take the largest sum.
template <typename From, typename To, typename T>
T ConditionNumber(const Transform<From, To, T>& transform) {
  const auto norm = [](const std::array<T, 16>& numbers) {
    T largest{0};
    for (std::size_t column = 0; column < 3; ++column) {
      T sum{0};
      for (std::size_t row = 0; row < 3; ++row) {
        sum += std::fabs(numbers.at((4 * row) + column));
      }
      largest = std::max(largest, sum);
    }
    return largest;
  };
  return norm(RowMajor<T>(transform)) * norm(RowMajor<T>(Inverse(transform)));
}

}  // namespace umbra::base::math::testing

UMBRA_ASSUME_NONNULL_END
