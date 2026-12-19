// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversion of Gf's vectors, quaternions and matrices into umbra's
// values. Gf is OpenUSD's math library. A Gf value becomes its components,
// or one of umbra's points, vectors, transforms and rotations. Each keeps
// the coordinate space Hydra gives it in
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). The
// render delegate converts each value where Hydra hands it over. Past that
// read, the render delegate computes only with umbra's math types.
//
// Gf and umbra's math agree on conventions, so the conversion copies the
// numbers and never reorders them:
//
// - Both store matrices row-major.
// - Both transform row vectors, p' = p M, with the translation in the last
//   row (see include/umbra/base/math/transform.h).
// - Both write a quaternion q = r + v as its real part r and its imaginary
//   vector v = (i, j, k).
//
// Every value widens to double. Then composing and blending transforms
// loses no precision before render data narrows what it needs. Only a
// mesh's points stay in the float Hydra gives them in.

#pragma once

#include <array>
#include <cstddef>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/rotation.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// The components of a Gf vector of 2, 3 or 4 (GfVec2i, GfVec3f, GfVec4d,
// ...), as T. They are read from the named fields in the order x, y, z, w.
// The conversion to T is a static_cast. GfHalf widens exactly, and a
// narrowing T rounds to nearest.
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

// The components of a square Gf matrix (GfMatrix3f, GfMatrix4d, ...), as T,
// row-major. Element (row, column) sits at row × rows + column, the order
// Transform::FromRows takes. N is the count of elements, 9 or 16.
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

// A Gf vector of 3 (GfVec3f, GfVec3d, GfVec3h) as a point of `Space`, the
// space Hydra gives it in. T is double, unless a caller keeps Hydra's float.
template <typename Space, typename T = double, typename Vector>
  requires(Vector::dimension == 3)
base::math::Point<Space, T> PointOf(const Vector& vector) {
  const std::array<T, 3> components = Components<T, 3>(vector);
  return {components.at(0), components.at(1), components.at(2)};
}

// A Gf vector of 3 (GfVec3f, GfVec3d, GfVec3h) as a vector of `Space`, the
// space Hydra gives it in, in double.
template <typename Space, typename Vector>
  requires(Vector::dimension == 3)
base::math::Vectord<Space> VectorOf(const Vector& vector) {
  const std::array<double, 3> components = Components<double, 3>(vector);
  return {components.at(0), components.at(1), components.at(2)};
}

// The transform from `From` to `To` whose matrix, for row vectors, is
// `numbers`, row-major. Element (row, column) sits at 4 × row + column.
template <typename From, typename To>
base::math::Transformd<From, To> TransformOfRows(
    const std::array<double, 16>& numbers) {
  return base::math::Transformd<From, To>::FromRows(numbers);
}

// A 4 × 4 Gf matrix (GfMatrix4f, GfMatrix4d) as the transform from `From`
// to `To` that Hydra means, in double. Like Gf's, it is a transform for row
// vectors, copied element for element and not transposed. Its translation
// stays in the stage's units (see
// include/umbra/render/frontend/delegate/meters.h).
template <typename From, typename To, typename Matrix>
  requires(Matrix::numRows == 4 && Matrix::numColumns == 4)
base::math::Transformd<From, To> TransformOf(const Matrix& matrix) {
  return TransformOfRows<From, To>(Components<double, 16>(matrix));
}

// A Gf vector of 3 (GfVec3f, GfVec3d, GfVec3h) that holds a unitless scale
// per axis, as the transform within `Space` that applies it:
// diag(x, y, z, 1).
template <typename Space, typename Vector>
  requires(Vector::dimension == 3)
base::math::Transformd<Space, Space> ScaleOf(const Vector& scale) {
  const std::array<double, 3> factors = Components<double, 3>(scale);
  const std::array<double, 16> numbers{
      factors.at(0), 0.0,           0.0,           0.0,  //
      0.0,           factors.at(1), 0.0,           0.0,  //
      0.0,           0.0,           factors.at(2), 0.0,  //
      0.0,           0.0,           0.0,           1.0,
  };
  return TransformOfRows<Space, Space>(numbers);
}

// A Gf vector of 3 (GfVec3f, GfVec3d, GfVec3h) that holds a translation in
// the stage's units, as the transform within `Space` that applies it. The
// transform is the identity with the translation in its last row.
template <typename Space, typename Vector>
  requires(Vector::dimension == 3)
base::math::Transformd<Space, Space> TranslationOf(const Vector& translation) {
  const std::array<double, 3> offset = Components<double, 3>(translation);
  const std::array<double, 16> numbers{
      1.0,          0.0,          0.0,          0.0,  //
      0.0,          1.0,          0.0,          0.0,  //
      0.0,          0.0,          1.0,          0.0,  //
      offset.at(0), offset.at(1), offset.at(2), 1.0,
  };
  return TransformOfRows<Space, Space>(numbers);
}

// The components of a Gf quaternion (GfQuath, GfQuatf, GfQuatd), in double:
// the real part, then the imaginary vector, not normalized.
template <typename Quaternion>
  requires requires(const Quaternion& quaternion) {
    quaternion.GetReal();
    quaternion.GetImaginary();
  }
std::array<double, 4> QuaternionComponents(const Quaternion& quaternion) {
  const std::array<double, 3> imaginary =
      Components<double, 3>(quaternion.GetImaginary());
  return {
      static_cast<double>(quaternion.GetReal()),
      imaginary.at(0),
      imaginary.at(1),
      imaginary.at(2),
  };
}

// A Gf quaternion (GfQuath, GfQuatf, GfQuatd) as the rotation within
// `Space` it stands for, in double. The quaternion is normalized first,
// since q and q/|q| are the same rotation. The zero quaternion gives the
// identity (see include/umbra/base/math/rotation.h).
template <typename Space, typename Quaternion>
base::math::Rotationd<Space, Space> RotationOf(const Quaternion& quaternion) {
  const std::array<double, 4> components = QuaternionComponents(quaternion);
  return base::math::Rotationd<Space, Space>::OfQuaternion(
      components.at(0), components.at(1), components.at(2), components.at(3));
}

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
