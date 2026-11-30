// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What umbra does with Imath's transforms that Imath has no function for
// (docs/adr/0019-imath-is-the-math-framework.md): the affine image of a
// point, single-source, and a transform's numbers row by row, which the
// layouts of Embree, OptiX and OpenEXR are built from. These functions
// never allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Every transform in umbra is affine and for row vectors. A point
// p = (x, y, z), in meters, is the row [x y z 1] in homogeneous
// coordinates, and its image by the 4×4 matrix M is the product
// [x y z 1]·M. An affine M has the block form
//
//   M = | A  0 |
//       | t  1 |
//
// with A the 3×3 linear part (rotation, scale and shear, unitless), t the
// translation, a row of three lengths in meters, and the last column
// (0, 0, 0, 1)ᵀ. So
//
//   point:  p' = p·A + t
//   vector: v' = v·A
//
// A vector v (a direction, or the difference of two points) is the row
// [v 0]: its w of 0 drops the translation, which Imath's multDirMatrix
// computes. Since the matrix multiplies on the right, transforms compose
// left to right: p·M₁·M₂ applies M₁ first, so an object-to-world transform
// is the object's local transform times its parent's.
//
// A normal n is not a vector of that kind. It is defined by being
// perpendicular to every tangent v of its surface, n·vᵀ = 0, and that must
// hold after the transform: n'·(v·A)ᵀ = n'·Aᵀ·vᵀ = 0 for every tangent v,
// which holds when n'·Aᵀ ∝ n, so n' ∝ n·(A⁻¹)ᵀ, the inverse transpose of
// the linear part. With a rotation, (A⁻¹)ᵀ = A and a normal transforms as
// a vector; with a non-uniform scale it does not, and v·A would tilt the
// normal off its surface. Only the direction of a normal matters, so a
// device may use the cofactor matrix of A, which is (A⁻¹)ᵀ times det A,
// and renormalize (src/device/cpu/trace.cc does so). It divides by
// nothing, and stays defined where A has no inverse: a transform that
// flattens space onto a plane (rank 2) still gives that plane's normal.
// Only for a linear part of rank ≤ 1, one that flattens space to a line or
// a point, is the cofactor matrix zero, and the normal with it.
//
// An affine transform keeps ratios along a line: the point at a fraction s
// of the way from a to b maps to the point at the fraction s of the way
// from a' to b'. So a ray o + t·d maps to o' + t·d' with the same t: a hit
// found at distance t in an object's or a light's space is the hit at the
// same t in the world, provided the direction is not renormalized in
// between (see include/umbra/device/light_shapes.h).
//
// Motion. A prim that moves within the shutter has several transforms, its
// motion samples, equally spaced over it from when it opens, at time 0, to
// when it closes, at 1. Its transform at a time τ between is interpolated
// linearly, entry by entry, between the two samples that bracket τ, as
// Embree and OptiX interpolate the instances they trace, so that what the
// integrator places at τ is where the rays meet it.

#ifndef UMBRA_DEVICE_TRANSFORMS_H_
#define UMBRA_DEVICE_TRANSFORMS_H_

#include <Imath/ImathFun.h>
#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <type_traits>

#include "umbra/core/safety.h"
#include "umbra/device/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The image p·A + t of the point `point` by the affine transform
// `transform`: its linear part, then its translation, in the units of the
// translation (meters for every transform of render data). Imath has none:
// its point transforms, multVecMatrix and Vec3 * Matrix44, divide by w, the
// product with the last column, which an affine transform makes 1 only up
// to rounding once its numbers are interpolated, and which costs a
// division per point. A transform whose last column is not (0, 0, 0, 1)ᵀ,
// a projection, gives a wrong point here.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Vec3<T> TransformPoint(
    const Imath::Matrix44<T>& transform,
    const Imath::Vec3<T>& point) UMBRA_NONBLOCKING {
  Imath::Vec3<T> image(T{0});
  transform.multDirMatrix(point, image);
  return image + transform.translation();
}

// The transform at `time`, from 0 when the shutter opens to 1 when it
// closes, of a prim whose motion samples are `samples`, at least one: the
// samples interpolated linearly, entry by entry, between the two that
// bracket it.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::M44f TransformAt(
    std::span<const Imath::M44f> samples, float time) UMBRA_NONBLOCKING {
  const auto count = static_cast<std::uint32_t>(samples.size());
  if (count <= 1) {
    return samples.front();
  }
  // τ (K − 1): where the time falls among the samples, which are 1 apart.
  const float position = time * static_cast<float>(count - 1);
  // The first sample of the last pair: at τ = 1 the interpolation runs
  // from it with λ = 1, rather than past the end.
  const std::uint32_t last = count - 2;
  const auto floor = static_cast<std::uint32_t>(std::fmax(position, 0.0F));
  const std::uint32_t index = floor < last ? floor : last;
  // Device code has no at(); the index stays below `count`.
  const auto before = std::next(samples.begin(), index);
  return Imath::lerp(*before, *std::next(before),
                     position - static_cast<float>(index));
}

namespace transforms_internal {

// `value` as T: itself when it is a T already, so that no cast appears
// where none is needed, and a narrowing one (double to float) is explicit.
template <typename T, typename S>
[[nodiscard]] constexpr T Converted(S value) {
  if constexpr (std::is_same_v<T, S>) {
    return value;
  } else {
    return static_cast<T>(value);
  }
}

}  // namespace transforms_internal

// The 16 numbers of `matrix`, row by row, as T: m₀₀ m₀₁ m₀₂ m₀₃ m₁₀ ... m₃₃,
// the translation at indices 12 to 14. The same 16 numbers are the matrix
// for column vectors, Mᵀ, read column by column, which Embree takes as
// RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR; OptiX's 3×4 instance transform for
// column vectors is the transpose of the first three columns; OpenEXR's
// worldToNDC header attribute is for row vectors and takes them as they
// are. Host code: it uses at(), which device code lacks.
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
