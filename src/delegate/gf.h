// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The vectors, quaternions and matrices of Gf, OpenUSD's math library, as
// the numbers umbra holds them in: their components, or Imath's types, which
// ImathOf converts them to where Hydra hands them over
// (docs/adr/0019-imath-is-the-math-framework.md). Past that read the render
// delegate computes only with Imath.
//
// Gf and Imath agree on conventions, so the conversion copies numbers and
// never reorders them: both store matrices row-major and transform row
// vectors, p' = p M, the translation in the last row
// (see include/umbra/device/transforms.h); both write a quaternion
// q = r + v as its real part r and its imaginary vector v = (i, j, k).
// Everything widens to double, so that composing and interpolating
// transforms loses no precision before render data narrows what it needs.

#ifndef UMBRA_DELEGATE_GF_H_
#define UMBRA_DELEGATE_GF_H_

#include <Imath/ImathMatrix.h>
#include <Imath/ImathQuat.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstddef>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The components of a Gf vector of 2, 3 or 4 (GfVec2i, GfVec3f, GfVec4d,
// ...), as T, read from its named fields in the order x, y, z, w. The
// conversion to T is a static_cast: GfHalf widens exactly, and a narrowing
// T rounds to nearest.
template <typename T, std::size_t N, typename Vector>
  requires(Vector::dimension == N)
std::array<T, N> Components(const Vector& vector) {
  if constexpr (N == 2) {
    return {static_cast<T>(vector.x), static_cast<T>(vector.y)};
  } else if constexpr (N == 3) {
    return {
        static_cast<T>(vector.x),
        static_cast<T>(vector.y),
        static_cast<T>(vector.z),
    };
  } else {
    static_assert(N == 4);
    return {
        static_cast<T>(vector.x),
        static_cast<T>(vector.y),
        static_cast<T>(vector.z),
        static_cast<T>(vector.w),
    };
  }
}

// The components of a square Gf matrix (GfMatrix3f, GfMatrix4d, ...), as
// T, row-major: element (row, column) at row × rows + column, the order
// Imath's constructors take them in. N is the count of elements, 9 or 16.
template <typename T, std::size_t N, typename Matrix>
  requires(Matrix::numRows * Matrix::numColumns == N)
std::array<T, N> Components(const Matrix& matrix) {
  constexpr std::size_t kRows = Matrix::numRows;
  std::array<T, N> components{};
  for (std::size_t row = 0; row < kRows; ++row) {
    const std::array<T, kRows> values =
        Components<T, kRows>(matrix.GetRow(static_cast<int>(row)));
    for (std::size_t column = 0; column < kRows; ++column) {
      components.at((row * kRows) + column) = values.at(column);
    }
  }
  return components;
}

// A Gf vector of 3 (GfVec3f, GfVec3d, GfVec3h) converted to Imath's, in
// double.
template <typename Vector>
  requires(Vector::dimension == 3)
Imath::V3d ImathOf(const Vector& vector) {
  const std::array<double, 3> components = Components<double, 3>(vector);
  return {components.at(0), components.at(1), components.at(2)};
}

// A Gf quaternion (GfQuath, GfQuatf, GfQuatd) converted to Imath's, in
// double: the same real part and imaginary vector, not normalized. Its
// rotation matrix is a rotation only for a unit quaternion, which USD asks
// orientations to be.
template <typename Quaternion>
  requires requires(const Quaternion& quaternion) {
    quaternion.GetReal();
    quaternion.GetImaginary();
  }
Imath::Quatd ImathOf(const Quaternion& quaternion) {
  return {
      static_cast<double>(quaternion.GetReal()),
      ImathOf(quaternion.GetImaginary()),
  };
}

// A 4x4 Gf matrix (GfMatrix4f, GfMatrix4d) converted to Imath's, in double:
// a transform for row vectors, as Gf's is, element for element and not
// transposed. Its translation stays in the stage's units; see
// src/delegate/meters.h.
template <typename Matrix>
  requires(Matrix::numRows == 4 && Matrix::numColumns == 4)
Imath::M44d ImathOf(const Matrix& matrix) {
  const std::array<double, 16> values = Components<double, 16>(matrix);
  return {
      values.at(0),  values.at(1),  values.at(2),  values.at(3),
      values.at(4),  values.at(5),  values.at(6),  values.at(7),
      values.at(8),  values.at(9),  values.at(10), values.at(11),
      values.at(12), values.at(13), values.at(14), values.at(15),
  };
}

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_GF_H_
