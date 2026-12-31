// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Splitting a transform into a stretch, a rotation and a translation, and
// putting it back together. This file owns the split, which is called the polar
// decomposition.
//
// The problem. An object moves while the camera's shutter is open. umbra knows
// its transform at a few times, and needs it at the times in between. Mixing
// the numbers of two transforms (include/umbra/base/math/transform.h) is right
// for an object that slides, and wrong for one that turns: it shrinks on the
// way (include/umbra/base/math/rotation.h).
//
// The solution. Split each transform into parts that can each be blended in the
// way that suits it, blend the parts, and put them together again.
// include/umbra/render/frontend/delegate/motion.h does so for motion blur.
//
// The parts. Any transform that does not flatten space does the same as these
// three, one after the other:
//
//             S: stretch          R: rotate          t: translate
//
//    ┌──┐       ┌──────┐            ┌──┐                    ┌──┐
//    │  │ ───▶  │      │     ───▶   │  │        ───▶        │  │
//    └──┘       └──────┘            │  │                    │  │
//                                   └──┘                    └──┘
//
// - The stretch S scales along three lines that are at right angles to each
//   other. The lines need not be the axes. So a stretch along a slanted line,
//   which makes a square lean, is one too. It turns nothing. It works within
//   the space that the transform starts from.
// - The rotation R turns the result into the space that the transform gives.
// - The translation t moves it there.
//
// For row vectors, with S and R as 3 × 3 matrices, a point p goes to
//
//   p·S·R + t
//
// so the linear part of the transform is A = S·R. S is symmetric: its number in
// row i and column j is also its number in row j and column i. A matrix that
// only stretches along lines at right angles always is.
//
// Mirrors. A rotation cannot mirror, however far it turns. So when the
// transform mirrors, the mirror has to go into the stretch. For example, take
// the scale by −1 along x, which mirrors left and right. It is split into a
// stretch by −1 along all three axes, and a half turn about x. The half turn
// undoes the −1 along y and z, and leaves the one along x.
//
// Transforms without a split. A transform that flattens space, such as a scale
// by 0 along an axis, has a determinant of 0
// (include/umbra/base/math/transform.h). More than one rotation then gives the
// same flat result, so none of them can be told to be the right one. Such a
// transform is called singular. Decompose returns none for it, and for one
// whose determinant is nearly 0.
//
// How the parts are found:
//
// 1. Imath's singular value decomposition splits A into a product of three,
//    U·Σ·Vᵀ. Σ scales along the axes. U and Vᵀ keep all lengths, so each is a
//    rotation, or a rotation and a mirror.
// 2. Leaving the scale out gives R = U·Vᵀ. Of all the matrices that keep
//    lengths, it is the closest to A.
// 3. If R mirrors, its determinant is −1. All its numbers change sign, which
//    makes the determinant 1, and R a rotation.
// 4. The stretch is what is left: S = A·Rᵀ. Rᵀ, the matrix R with its rows as
//    columns, is the rotation that undoes R. When step 3 changed the sign of R,
//    S takes the −1, and holds the mirror.
// 5. The nine numbers of R become a quaternion, one of Imath's
//    (docs/adr/0067-the-rest-of-imath-carries-its-space.md).
//
// Why these parts and not others. Transforms can be split in other ways.
// OpenUSD's GfMatrix4d::Factor makes this same split, so a transform blends in
// umbra as it blends under OpenUSD's. Imath has no polar decomposition. Its
// extractSHRT and extractAndRemoveScalingAndShear straighten the axes one after
// another, a method called Gram-Schmidt. Under a shear or a scale that differs
// between axes, their rotation differs from this one.
//
// The largest scale. The three numbers of Σ are how much the transform
// stretches lengths along three lines at right angles to each other. The
// largest is the most that it stretches a length in any direction.
// LargestScale gives it, for a transform that flattens space too.
//
// In the code. Each part is typed by the space it works in. The file is host
// code.
//
// Sources:
// - Ken Shoemake and Tom Duff, "Matrix Animation and Polar Decomposition",
//   Graphics Interface, 1992; interpolating the polar decomposition's stretch
//   and rotation apart.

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

// A stretch within `Space`, for row vectors, of scalar T: the symmetric 3×3
// matrix S of a polar decomposition. It scales along three lines at right
// angles to each other.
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
  // S. Its three scales are all positive for a transform that does not mirror.
  // For one that mirrors, they are all negative, and hold the mirror.
  Stretch<From, T> stretch;
  // R, a rotation without a mirror.
  Rotation<From, To, T> rotation;
  // t, in the units of the transform's translation: how far the transform
  // moves the origin.
  Vector<To, T> translation;
};

namespace decomposition_internal {

// The least size of the determinant of a linear part that is not singular, as
// OpenUSD's GfMatrix4d::Factor takes it. Below it, the transform flattens
// space, or nearly does.
inline constexpr double kSingular = 1e-10;

// The linear part of `transform`: the first three numbers of its first three
// rows.
template <typename From, typename To, typename T>
[[nodiscard]] Imath::Matrix33<T> LinearPart(
    const Transform<From, To, T>& transform) {
  const std::array<T, 16>& numbers = transform.Rows();
  return Imath::Matrix33<T>(numbers.at(0), numbers.at(1), numbers.at(2),
                            numbers.at(4), numbers.at(5), numbers.at(6),
                            numbers.at(8), numbers.at(9), numbers.at(10));
}

}  // namespace decomposition_internal

// `transform` split into its three parts. It is none when the linear part is
// singular, that is, when the size of its determinant is below 10⁻¹⁰.
template <typename From, typename To, typename T>
[[nodiscard]] std::optional<Decomposition<From, To, T>> Decompose(
    const Transform<From, To, T>& transform) {
  const std::array<T, 16>& numbers = transform.Rows();
  const Imath::Matrix33<T> linear =
      decomposition_internal::LinearPart(transform);
  if (std::abs(linear.determinant()) < decomposition_internal::kSingular) {
    return std::nullopt;
  }
  Imath::Matrix33<T> left;
  Imath::Vec3<T> singular(T{0});
  Imath::Matrix33<T> right;
  Imath::jacobiSVD(linear, left, singular, right);
  // A = U·Σ·Vᵀ, so U·Vᵀ is the closest matrix to it that keeps all lengths.
  Imath::Matrix33<T> proper = left * right.transposed();
  // A mirror (determinant −1) is no rotation. Changing the sign of all nine
  // numbers changes the sign of the determinant. The stretch below then takes
  // the −1.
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

// The most that `transform` stretches a length, in any direction. It is never
// negative, even when the transform mirrors. It is 0 when the transform brings
// all of space to one point.
template <typename From, typename To, typename T>
[[nodiscard]] T LargestScale(const Transform<From, To, T>& transform) {
  Imath::Matrix33<T> left;
  Imath::Vec3<T> singular(T{0});
  Imath::Matrix33<T> right;
  Imath::jacobiSVD(decomposition_internal::LinearPart(transform), left,
                   singular, right);
  // Imath sorts the three from the largest to the smallest.
  return singular.x;
}

// The transform that `parts` stand for: the linear part S·R and the translation
// t. It undoes Decompose.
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
