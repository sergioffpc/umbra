// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversion of the vectors, quaternions and matrices that Hydra gives into
// umbra's values.
//
// The problem. OpenUSD has a math library of its own, Gf. A GfVec3f is three
// numbers, and does not say whether they are a point, a move or a scale, nor in
// which space. umbra's types say both, so that the compiler refuses to mix them
// up (include/umbra/base/math/spaces.h). Hydra hands over Gf's types.
//
// The solution. The render delegate converts each value where it reads it from
// Hydra. The caller names what the value is and its space there, as in
// PointOf<Object>(value). After that, it computes with umbra's types alone
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
//
// The numbers are copied, and never reordered, because the two libraries agree:
//
// - Both store a matrix row after row.
// - Both multiply a point from the left, p · M, so the move is in the last row
//   (include/umbra/base/math/transform.h).
// - Both write a quaternion, the four numbers of a rotation
//   (include/umbra/base/math/rotation.h), as a real part r and an imaginary
//   vector (i, j, k).
//
// Every value becomes a double, so that multiplying and blending many
// transforms loses nothing that counts. Render data narrows what it needs
// afterwards. Only the points of a mesh stay in the float that Hydra gives them
// in.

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
