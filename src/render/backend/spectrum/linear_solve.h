// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Three linear equations in three unknowns. Making the spectral tables solves
// them for two things: the daylight of a given white, and each step toward a
// color's polynomial. They are numbers of color, with no coordinate space. So
// none of umbra::base::math's types holds them.

#pragma once

#include <array>
#include <cstddef>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum::build {

// Three numbers: a color, coefficients, or one row of a matrix.
using Triple = std::array<double, 3>;
// Three rows.
using Matrix = std::array<Triple, 3>;

// `left` · `right`.
[[nodiscard]] constexpr double Dot(const Triple& left, const Triple& right) {
  return (std::get<0>(left) * std::get<0>(right)) +
         (std::get<1>(left) * std::get<1>(right)) +
         (std::get<2>(left) * std::get<2>(right));
}

// `matrix` times the column `vector`.
// NOLINTNEXTLINE(umbra-unit-time): a product of a matrix, not a time.
[[nodiscard]] constexpr Triple Times(const Matrix& matrix,
                                     const Triple& vector) {
  return {
      Dot(std::get<0>(matrix), vector),
      Dot(std::get<1>(matrix), vector),
      Dot(std::get<2>(matrix), vector),
  };
}

// `left` × `right`, perpendicular to both.
[[nodiscard]] constexpr Triple Perpendicular(const Triple& left,
                                             const Triple& right) {
  return {
      (std::get<1>(left) * std::get<2>(right)) -
          (std::get<2>(left) * std::get<1>(right)),
      (std::get<2>(left) * std::get<0>(right)) -
          (std::get<0>(left) * std::get<2>(right)),
      (std::get<0>(left) * std::get<1>(right)) -
          (std::get<1>(left) * std::get<0>(right)),
  };
}

// The x of `matrix` x = `value`. The determinant of `matrix` is not 0. Each
// cross product of two rows is perpendicular to both. So each row of the
// product keeps one term. With rows r₀, r₁ and r₂:
//
//   x = (v₀ r₁×r₂ + v₁ r₂×r₀ + v₂ r₀×r₁) / (r₀ · r₁×r₂)
[[nodiscard]] constexpr Triple Solve(const Matrix& matrix,
                                     const Triple& value) {
  const Triple first = Perpendicular(std::get<1>(matrix), std::get<2>(matrix));
  const Triple second = Perpendicular(std::get<2>(matrix), std::get<0>(matrix));
  const Triple third = Perpendicular(std::get<0>(matrix), std::get<1>(matrix));
  const double determinant = Dot(std::get<0>(matrix), first);
  Triple solution{};
  for (std::size_t row = 0; row < solution.size(); ++row) {
    solution.at(row) = ((std::get<0>(value) * first.at(row)) +
                        (std::get<1>(value) * second.at(row)) +
                        (std::get<2>(value) * third.at(row))) /
                       determinant;
  }
  return solution;
}

}  // namespace umbra::render::backend::spectrum::build

UMBRA_ASSUME_NONNULL_END
