// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Solves three equations with three unknowns, such as
//
//   1 x + 1 y + 0 z = 3
//   0 x + 1 y + 1 z = 5
//   1 x + 0 y + 1 z = 4
//
// whose answer is x = 1, y = 2 and z = 3. The equations are linear: each
// unknown is only multiplied by a number and added. The nine numbers on the
// left are a matrix, three rows of three. The numbers on the right are the
// value.
//
// Making the spectral tables needs this twice: for the three amounts of
// daylight that make white (src/render/backend/spectrum/observer_table.cc), and
// for each step toward the spectrum of a color
// (src/render/backend/spectrum/uplift_solver.h).
//
// These triples are numbers of color, and have no place in space. So none of
// the types of umbra::base::math holds them.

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

// `left` · `right`, the dot product: the sum of the products of the numbers in
// the same place. It is 0 when the two are perpendicular
// (include/umbra/base/math/direction.h).
[[nodiscard]] constexpr double Dot(const Triple& left, const Triple& right) {
  return (std::get<0>(left) * std::get<0>(right)) +
         (std::get<1>(left) * std::get<1>(right)) +
         (std::get<2>(left) * std::get<2>(right));
}

// `matrix` times `vector`: the dot product of each row with `vector`. This is
// the left side of three equations, with `vector` in the place of the unknowns.
// NOLINTNEXTLINE(custom-umbra-unit-time): a product of a matrix, not a time.
[[nodiscard]] constexpr Triple Times(const Matrix& matrix,
                                     const Triple& vector) {
  return {
      Dot(std::get<0>(matrix), vector),
      Dot(std::get<1>(matrix), vector),
      Dot(std::get<2>(matrix), vector),
  };
}

// `left` × `right`, the cross product: a triple perpendicular to both
// (include/umbra/base/math/values.h).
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

// The three unknowns x for which `matrix` times x is `value`. The determinant
// of `matrix`, the number below the line, is not 0.
//
// How it works. Call the rows r₀, r₁ and r₂, and the value v₀, v₁ and v₂. The
// cross product r₁×r₂ is perpendicular to r₁ and to r₂, so its dot product with
// either is zero. Take that triple as x. Then only the first equation gives
// anything but zero, and the triple can be scaled to give v₀ there. The
// products r₂×r₀ and r₀×r₁ do the same for the second and the third equation.
// The sum of the three meets all three equations at once:
//
//   x = (v₀ r₁×r₂ + v₁ r₂×r₀ + v₂ r₀×r₁) / (r₀ · r₁×r₂)
//
// One division serves the three, because r₀ · r₁×r₂, r₁ · r₂×r₀ and r₂ · r₀×r₁
// are the same number.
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
