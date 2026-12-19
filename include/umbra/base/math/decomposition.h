// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The polar decomposition of an affine transform
// (include/umbra/base/math/transform.h) into a stretch, a rotation
// (include/umbra/base/math/rotation.h) and a translation, and back. Each part
// is typed by the space it acts in. This file owns the decomposition.
// include/umbra/render/frontend/delegate/motion.h says why motion blur blends
// transforms by it. The file is host code.
//
// The parts. For row vectors, a point p goes to p S R + t:
//
// - The stretch S acts in the space the transform starts from. S is a
//   symmetric 3×3 matrix that scales and shears.
// - The rotation R carries that space into the space the transform gives.
// - The translation t lies in the space the transform gives.
//
// So the affine transform is (see include/umbra/base/math/transform.h):
//
//   M = [ S R  0 ]
//       [  t   1 ]
//
// Mirrors. The factoring M₃ = S R of the 3×3 linear part is its polar
// decomposition. It picks the orthogonal matrix closest to M₃. That matrix
// is a rotation when det M₃ > 0. It is a reflection (determinant −1) when
// det M₃ < 0, for a transform that mirrors. umbra then negates the matrix,
// which makes it a rotation. S = M₃ Rᵀ takes the −1. So the stretch carries
// the mirror. For example, take the scale diag(−1, 1, 1). R is the half
// turn about x, diag(1, −1, −1), and S is −I.
//
// A transform whose linear part is singular has no polar decomposition.
// Its determinant is near 0, as for a scale of zero along some axis.
// Decompose returns none for it.
//
// The computation. Decompose takes the singular value decomposition
// A = U Σ Vᵀ of the linear part A, with Imath's Matrix33. Then R = U Vᵀ
// and S = A Rᵀ. R becomes one of Imath's quaternions
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). This is the
// decomposition that OpenUSD's GfMatrix4d::Factor makes. So a transform
// blends in umbra as it blends under OpenUSD's factoring.
//
// Imath has no polar decomposition of its own. Its extractSHRT and
// extractAndRemoveScalingAndShear orthogonalize the axes in turn
// (Gram-Schmidt). Under shear or non-uniform scale, their rotation differs
// from the polar one.
//
// Sources:
// - Ken Shoemake and Tom Duff, "Matrix Animation and Polar Decomposition",
//   Graphics Interface, 1992; interpolating the polar decomposition's
//   stretch and rotation apart.

#pragma once

#include <Imath/ImathMatrix.h>
#include <Imath/ImathMatrixAlgo.h>
#include <Imath/ImathQuat.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cmath>
#include <optional>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/rotation.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// A stretch within `Space`, for row vectors, of scalar T. It is the
// symmetric 3×3 S = U Σ Uᵀ of a polar decomposition, which scales and
// shears.
template <typename Space, typename T>
class Stretch {
 public:
  // The identity's matrix: no stretch at all.
  Stretch() = default;

  // Whether the two are the same stretch, number for number.
  friend bool operator==(const Stretch&, const Stretch&) = default;

 private:
  friend struct imath_internal::Access;

  // The stretch that `matrix` is.
  [[nodiscard]] static Stretch FromImath(const Imath::Matrix33<T>& matrix) {
    Stretch stretch;
    stretch.matrix_ = matrix;
    return stretch;
  }
  // Its matrix, as Imath holds it.
  [[nodiscard]] Imath::Matrix33<T> ToImath() const { return matrix_; }

  // Its matrix. The stretch is host code, so it need not copy as bytes.
  Imath::Matrix33<T> matrix_;
};

// A transform from `From` to `To` as p ↦ p S R + t, of scalar T (see the
// file's description).
template <typename From, typename To, typename T>
struct Decomposition {
  // S. It is positive definite for a proper transform. For a transform
  // that mirrors, it is negative definite, and holds the mirror.
  Stretch<From, T> stretch;
  // R, a proper rotation.
  Rotation<From, To, T> rotation;
  // t, in the units of the transform's translation: how far the transform
  // moves the origin.
  Vector<To, T> translation;
};

namespace decomposition_internal {

// The least magnitude of the determinant of a linear part that is not
// singular, as OpenUSD's GfMatrix4d::Factor takes it.
inline constexpr double kSingular = 1e-10;

}  // namespace decomposition_internal

// `transform` decomposed. It is none when the linear part is singular,
// that is, when its determinant's magnitude is below 10⁻¹⁰.
template <typename From, typename To, typename T>
[[nodiscard]] std::optional<Decomposition<From, To, T>> Decompose(
    const Transform<From, To, T>& transform) {
  const std::array<T, 16>& numbers = transform.Rows();
  const Imath::Matrix33<T> linear(numbers.at(0), numbers.at(1), numbers.at(2),
                                  numbers.at(4), numbers.at(5), numbers.at(6),
                                  numbers.at(8), numbers.at(9), numbers.at(10));
  if (std::abs(linear.determinant()) < decomposition_internal::kSingular) {
    return std::nullopt;
  }
  Imath::Matrix33<T> left;
  Imath::Vec3<T> singular(T{0});
  Imath::Matrix33<T> right;
  Imath::jacobiSVD(linear, left, singular, right);
  // A = U Σ Vᵀ, so U Vᵀ is the orthogonal matrix closest to it.
  Imath::Matrix33<T> proper = left * right.transposed();
  // A mirror (determinant −1) is no rotation. Negating a 3×3 flips the sign
  // of its determinant. The stretch below then takes the −1.
  if (proper.determinant() < T{0}) {
    proper *= T{-1};
  }
  return Decomposition<From, To, T>{
      .stretch = imath_internal::FromImath<Stretch<From, T>>(
          linear * proper.transposed()),
      .rotation = imath_internal::FromImath<Rotation<From, To, T>>(
          Imath::extractQuat(Imath::Matrix44<T>(proper, Imath::Vec3<T>(T{0})))),
      .translation = {numbers.at(12), numbers.at(13), numbers.at(14)},
  };
}

// The transform that `parts` stand for: linear part S R, translation t. It
// is the inverse of Decompose.
template <typename From, typename To, typename T>
[[nodiscard]] Transform<From, To, T> Recompose(
    const Decomposition<From, To, T>& parts) {
  const Imath::Matrix33<T> linear =
      imath_internal::ToImath(parts.stretch) *
      imath_internal::ToImath(parts.rotation).toMatrix33();
  const Vector<To, T>& translation = parts.translation;
  const std::array<T, 16> numbers{
      linear.x[0][0],  linear.x[0][1],  linear.x[0][2],  T{0},  //
      linear.x[1][0],  linear.x[1][1],  linear.x[1][2],  T{0},  //
      linear.x[2][0],  linear.x[2][1],  linear.x[2][2],  T{0},  //
      translation.x(), translation.y(), translation.z(), T{1},
  };
  return Transform<From, To, T>::FromRows(numbers);
}

// The stretch `fraction` of the way from `start` to `end`, number by
// number: start (1 − fraction) + end fraction. The result is symmetric, as
// both ends are.
template <typename Space, typename T>
[[nodiscard]] Stretch<Space, T> Lerp(const Stretch<Space, T>& start,
                                     const Stretch<Space, T>& end,
                                     std::type_identity_t<T> fraction) {
  return imath_internal::FromImath<Stretch<Space, T>>(
      (imath_internal::ToImath(start) * (T{1} - fraction)) +
      (imath_internal::ToImath(end) * fraction));
}

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
