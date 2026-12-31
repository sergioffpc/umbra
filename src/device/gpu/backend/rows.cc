// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a transform is laid out for OptiX. Its numbers, row by row, are written
// column by column, and the last column is left out. See rows.h for the two
// layouts.

#include "rows.h"

#include <array>
#include <cstddef>

namespace umbra::device::gpu::backend {

std::array<float, 12> RowsOf(const std::array<float, 16>& numbers) {
  // Row `row` of the result is column `row` of the matrix. Its fourth number
  // comes from the matrix's last row, the shift.
  std::array<float, 12> rows{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      rows.at((row * 4) + column) = numbers.at((column * 4) + row);
    }
  }
  return rows;
}

}  // namespace umbra::device::gpu::backend
