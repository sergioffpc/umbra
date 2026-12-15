// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The input domains of umbra's math types, for the property tests
// (FUZZ_TEST, see tests/main.cc): the sets of values a property is stated
// over, from which FuzzTest draws the inputs it checks. Each is defined
// here once, for every test that states a property over the same kind of
// value.
//
// A domain holds its edge values: they are the inputs where a helper built
// on floating-point arithmetic fails, and drawing them by chance from a
// range of 2³⁰ floats would almost never happen. A domain with edges draws
// one of them about half the time, through OneOf, and the rest of its range
// otherwise. The edges are those of the sampler and the lens: a uniform of
// exactly 0 or of the largest float below 1, a coordinate of 0, a direction
// along an axis.
//
// The transforms are invertible by construction, rather than filtered from
// arbitrary matrices, so that their condition number, the factor by which they
// can magnify a rounding error, is bounded: a scale of at most 8 and at least
// 1/8 along each axis gives at most 64 in the 2-norm, 192 in ConditionNumber's,
// and the properties state their tolerances in its terms.

#pragma once

#include <fuzztest/fuzztest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/math/direction.h"
#include "umbra/math/rotation.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math::testing {

// The largest float below 1: the last value a uniform in [0, 1) takes.
inline constexpr float kBelowOne = 0x1.fffffep-1F;

// The largest coordinate, in absolute value, that Coordinates draws, in
// meters: a scene a kilometer across.
inline constexpr double kLargestCoordinate = 1000.0;

// The largest scale along an axis that InvertibleTransforms draws; the
// smallest is its reciprocal.
inline constexpr double kLargestScale = 8.0;

// A uniform in [0, 1), as the sampler draws it, with its edges 0 and
// kBelowOne.
fuzztest::Domain<float> Uniforms();

// A coordinate in meters, from −kLargestCoordinate to kLargestCoordinate,
// with its edges 0, ±1 and the two ends.
fuzztest::Domain<double> Coordinates();

// A scale along one axis, of either sign, from 1/kLargestScale to
// kLargestScale in magnitude: a mirror among them, and 1, the identity's.
fuzztest::Domain<double> Scales();

// An angle of rotation, in radians, over a whole turn, with the quarter
// turns, whose sines and cosines are 0 and ±1.
fuzztest::Domain<core::Radians<double>> Angles();

// A vector of `Space`, each of its coordinates drawn from Coordinates.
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

// A direction of `Space`: one of the six along an axis, or any other,
// normalized from a vector of Vectors whose length in T is not 0.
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

// An invertible affine transform from `From` to `To`: a scale along each
// axis drawn from Scales, then a rotation by an angle from Angles about a
// direction from Directions, then a translation by coordinates from
// Coordinates, for row vectors. Its condition number is at most the ratio
// of the largest scale to the smallest, kLargestScale², in the 2-norm, and
// 3·kLargestScale² in ConditionNumber's, where a rotation's norm reaches √3.
template <typename From, typename To, typename T = double>
fuzztest::Domain<Transform<From, To, T>> InvertibleTransforms() {
  return fuzztest::Map(
      [](double scale_x, double scale_y, double scale_z,
         const Direction<From, double>& axis, core::Radians<double> angle,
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

// The largest of the magnitudes of the coordinates of `point`: the scale
// of the rounding errors of an arithmetic that passes through it.
template <typename Space, typename T>
T LargestCoordinate(const Point<Space, T>& point) {
  return std::max(
      {std::fabs(point.x()), std::fabs(point.y()), std::fabs(point.z())});
}

// The condition number of the linear part A of `transform`, ‖A‖ ‖A⁻¹‖ in
// the norm that bounds a row vector's largest coordinate, A's largest
// column sum of magnitudes: the factor by which carrying a value through
// `transform` and back can magnify its rounding errors.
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

}  // namespace umbra::math::testing

UMBRA_ASSUME_NONNULL_END
