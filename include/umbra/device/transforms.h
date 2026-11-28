// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra does with Imath's transforms that Imath has no function for
// (docs/adr/0019-imath-is-the-math-framework.md): the affine image of a
// point, single-source, and a transform's numbers row by row, which the
// layouts of Embree, OptiX and OpenEXR are built from. Every transform is
// affine and for row vectors, its translation the last row. These functions
// never allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).

#ifndef UMBRA_DEVICE_TRANSFORMS_H_
#define UMBRA_DEVICE_TRANSFORMS_H_

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstddef>
#include <span>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/device/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The image of the point `point` by the affine transform `transform`: its
// linear part, then its translation. Imath has none: its point transforms,
// multVecMatrix and Vec3 * Matrix44, divide by w, the product with the last
// column, which an affine transform makes 1 only up to rounding once its
// numbers are interpolated, and which costs a division per point.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Vec3<T> TransformPoint(
    const Imath::Matrix44<T>& transform,
    const Imath::Vec3<T>& point) UMBRA_NONBLOCKING {
  Imath::Vec3<T> image(T{0});
  transform.multDirMatrix(point, image);
  return image + transform.translation();
}

namespace transforms_internal {

// `value` as T: itself when it is a T already.
template <typename T, typename S>
[[nodiscard]] constexpr T Converted(S value) {
  if constexpr (std::is_same_v<T, S>) {
    return value;
  } else {
    return static_cast<T>(value);
  }
}

}  // namespace transforms_internal

// The 16 numbers of `matrix`, row by row, as T.
template <typename T, typename S>
[[nodiscard]] inline std::array<T, 16> RowMajor(
    const Imath::Matrix44<S>& matrix) {
  std::array<T, 16> numbers{};
  std::size_t index = 0;
  for (const auto& row : std::span(matrix.x)) {
    for (const S value : std::span(row)) {
      numbers.at(index) = transforms_internal::Converted<T>(value);
      ++index;
    }
  }
  return numbers;
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_TRANSFORMS_H_
