// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The polar decomposition of an affine transform
// (include/umbra/math/transform.h) into a stretch, a rotation
// (include/umbra/math/rotation.h) and a translation, each typed by the
// space it acts in, and back. For row vectors a point p goes to
// p S R + t: the stretch S acts in the space the transform starts from,
// the rotation R carries that space into the one it gives, and the
// translation t is in the latter. This file owns the decomposition; why
// motion blur blends transforms by it: see src/delegate/motion.h.
//
// For row vectors (see include/umbra/math/transform.h) an affine transform
// is
//
//   M = [ S R  0 ]
//       [  t   1 ],
//
// with S a symmetric 3 × 3 stretch (scale and shear), R a rotation and t
// the translation. The factoring M₃ = S R of the 3 × 3 linear part is its
// polar decomposition, which picks the orthogonal matrix closest to M₃: a
// rotation when det M₃ > 0, but a reflection (determinant −1) when
// det M₃ < 0, a transform that mirrors. umbra then negates that matrix,
// which makes it a rotation, and S = M₃ Rᵀ takes the −1: a mirror is
// carried by the stretch. A transform whose linear part is singular
// (determinant near 0, a scale of zero along some axis) has no polar
// decomposition, and Decompose gives none.
//
// It computes with Imath's Matrix33, its singular value decomposition
// A = U Σ Vᵀ of the linear part A, from which R = U Vᵀ and S = A Rᵀ, and
// its quaternions (docs/adr/0067-the-rest-of-imath-carries-its-space.md).
// It is the decomposition OpenUSD's GfMatrix4d::Factor makes, so that a
// transform blends as it did before umbra's math. Imath has no polar
// decomposition of its own: extractSHRT and extractAndRemoveScalingAndShear
// orthogonalize the axes in turn (Gram-Schmidt), whose rotation differs
// from the polar one under shear or non-uniform scale. Host code.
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

#include "umbra/core/safety.h"
#include "umbra/math/rotation.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// A stretch within `Space`: the symmetric 3×3 S = U Σ Uᵀ of a polar
// decomposition, which scales and shears, for row vectors, of scalar T.
template <typename Space, typename T>
class Stretch {
 public:
  // The identity's matrix: no stretch at all.
  Stretch() = default;

  // Whether the two are the same stretch, number for number.
  friend bool operator==(const Stretch&, const Stretch&) = default;

 private:
  friend struct imath_internal::Access;

  // The stretch `matrix` is.
  [[nodiscard]] static Stretch FromImath(const Imath::Matrix33<T>& matrix) {
    Stretch stretch;
    stretch.matrix_ = matrix;
    return stretch;
  }
  // Its matrix, as Imath holds it.
  [[nodiscard]] Imath::Matrix33<T> ToImath() const { return matrix_; }

  // Its matrix: host code, which need not copy as bytes.
  Imath::Matrix33<T> matrix_;
};

// A transform from `From` to `To` as p ↦ p S R + t (see the file's
// description), of scalar T.
template <typename From, typename To, typename T>
struct Decomposition {
  // S: positive definite for a proper transform, negative definite for a
  // mirroring one, whose mirror it holds.
  Stretch<From, T> stretch;
  // R, a proper rotation.
  Rotation<From, To, T> rotation;
  // t, in the units of the transform's translation: how far it moves the
  // origin.
  Vector<To, T> translation;
};

namespace decomposition_internal {

// The least magnitude of the determinant of a linear part that is not
// singular, as OpenUSD's GfMatrix4d::Factor takes it.
inline constexpr double kSingular = 1e-10;

}  // namespace decomposition_internal

// `transform` decomposed, or none when its linear part is singular: its
// determinant's magnitude is below 10⁻¹⁰.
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
  // A mirror (determinant −1) is no rotation: negating a 3×3 flips its
  // determinant's sign, and the stretch below then takes the −1.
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

// The transform `parts` stand for: linear part S R, translation t. The
// inverse of Decompose.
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
// number: start (1 − fraction) + end fraction, a symmetric matrix as both
// are.
template <typename Space, typename T>
[[nodiscard]] Stretch<Space, T> Lerp(const Stretch<Space, T>& start,
                                     const Stretch<Space, T>& end,
                                     std::type_identity_t<T> fraction) {
  return imath_internal::FromImath<Stretch<Space, T>>(
      (imath_internal::ToImath(start) * (T{1} - fraction)) +
      (imath_internal::ToImath(end) * fraction));
}

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
