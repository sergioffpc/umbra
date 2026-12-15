// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The transforms in the layout OptiX takes: they cross from umbra's
// row-vector convention (include/umbra/device/render_data.h) to OptiX's
// column vectors here. Host code that needs neither CUDA nor OptiX.

#pragma once

#include <array>

#include "umbra/core/safety.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The 3×4 rows of the transform whose 16 numbers, row by row, are
// `numbers`, for column vectors, as OptiX takes a transform: the transform
// is for row vectors. A row vector is placed as p' = p·M, with M's bottom
// row the translation; OptiX places a column vector as p' = A·p + t. So A
// is the transpose of M's upper-left 3×3 and t is M's bottom row: row i of
// the result is column i of M.
[[nodiscard]] std::array<float, 12> RowsOf(
    const std::array<float, 16>& numbers);

// The 3×4 rows of `transform`, in float, as OptiX takes them: see the
// numbers' RowsOf. OptiX carries what it traverses from the space `From`
// to the space `To` by them.
template <typename From, typename To>
[[nodiscard]] std::array<float, 12> RowsOf(
    const math::Transformd<From, To>& transform) {
  return RowsOf(math::RowMajor<float>(transform));
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
