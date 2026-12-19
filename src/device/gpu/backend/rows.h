// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transforms in the layout that OptiX takes. Here they cross from
// umbra's row-vector convention (include/umbra/contract/prim/render_data.h) to
// OptiX's column vectors. The file is host code that needs neither CUDA nor
// OptiX.

#pragma once

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The 3×4 rows, for column vectors as OptiX takes them, of the transform
// whose 16 numbers, row by row, are `numbers`. The transform is for row
// vectors. A row vector is placed as p' = p·M, with M's bottom row the
// translation. OptiX places a column vector as p' = A·p + t. So A is the
// transpose of M's upper-left 3×3, and t is M's bottom row. Row i of the
// result is column i of M.
[[nodiscard]] std::array<float, 12> RowsOf(
    const std::array<float, 16>& numbers);

// The 3×4 rows of `transform`, in float, as OptiX takes them. See the
// RowsOf of numbers. OptiX carries what it traverses from the space `From`
// to the space `To` by these rows.
template <typename From, typename To>
[[nodiscard]] std::array<float, 12> RowsOf(
    const base::math::Transformd<From, To>& transform) {
  return RowsOf(base::math::RowMajor<float>(transform));
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
