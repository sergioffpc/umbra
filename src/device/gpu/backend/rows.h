// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Transforms in the layout that OptiX takes. umbra and OptiX write the same
// transform down in two ways, and this file turns one into the other. It is
// host code that needs neither CUDA nor OptiX.
//
// A transform takes a point p to 3 numbers, each a mix of the coordinates of p
// plus a shift (include/umbra/base/math/transform.h). umbra writes a point as a
// row, and the numbers that make x' stand one below the other, in the first
// column. OptiX writes a point as a column, and the numbers that make x' stand
// side by side, in the first row. The shift is t = (t_x, t_y, t_z):
//
//   umbra: 4 rows of 4               OptiX: 3 rows of 4
//
//   | a_x  a_y  a_z  0 |             | a_x  b_x  c_x  t_x |
//   | b_x  b_y  b_z  0 |     ──▶     | a_y  b_y  c_y  t_y |
//   | c_x  c_y  c_z  0 |             | a_z  b_z  c_z  t_z |
//   | t_x  t_y  t_z  1 |
//
// So row i of OptiX's layout is column i of umbra's. The last column of umbra's
// matrix is always 0, 0, 0, 1, and OptiX leaves it out.

#pragma once

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// OptiX's 3 rows of 4 numbers, one row after another, of the transform whose
// 4 rows of 4 are `numbers`. The transform is for row vectors, and the result
// for column vectors.
[[nodiscard]] std::array<float, 12> RowsOf(
    const std::array<float, 16>& numbers);

// OptiX's 3 rows of 4 numbers of `transform`, rounded to float. By them, OptiX
// carries what a ray meets from the space `From` to the space `To`.
template <typename From, typename To>
[[nodiscard]] std::array<float, 12> RowsOf(
    const base::math::Transformd<From, To>& transform) {
  return RowsOf(base::math::RowMajor<float>(transform));
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
