// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a transform is laid out for OptiX. Its numbers, in RowMajor order, are
// transposed into the three rows that OptiX takes. See rows.h for the
// conventions on both sides.

#include "rows.h"

#include <array>
#include <cstddef>

namespace umbra::device::gpu::backend {

std::array<float, 12> RowsOf(const std::array<float, 16>& numbers) {
  // The matrix's first three columns, transposed. Row `row` of the result is
  // column `row` of the matrix. Its fourth entry is the translation's
  // component.
  std::array<float, 12> rows{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      rows.at((row * 4) + column) = numbers.at((column * 4) + row);
    }
  }
  return rows;
}

}  // namespace umbra::device::gpu::backend
