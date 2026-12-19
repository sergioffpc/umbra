// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Projections into NDC (include/umbra/base/math/spaces.h). A projection is a
// projective 4×4 matrix, typed by the space it starts from. It is for row
// vectors, as every transform is. It holds the numbers of Imath's Matrix44,
// and forwards to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). It is
// single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// An affine transform keeps its last column (0, 0, 0, 1)ᵀ. So the w of a
// point's image [x y z 1]·M is 1 (see include/umbra/base/math/transform.h). A
// perspective projection does not. Its last column makes w the point's
// depth. The point's image is then the homogeneous divide:
//
//   (x', y', z') / w
//
// The divide shrinks what is farther away. For example, a point at depth 2
// lands half as far from the center as the same offset at depth 1.
//
// The divide is not affine. So a projection is not a Transform:
//
// - A projection takes points only. A vector or a normal has no image under
//   it that is a vector or a normal of NDC.
// - Nothing comes after a projection.
// - A transform before a projection composes into it. Transform<A, B> then
//   Projection<B> is a Projection<A>. For example, world-to-camera then
//   camera-to-NDC is world-to-NDC.

#pragma once

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cstddef>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// A projection from the space `From` into NDC, for row vectors, of scalar
// T. It holds exactly the numbers of its matrix.
template <typename From, typename T>
class Projection {
 public:
  // The identity's matrix: a value to assign over.
  constexpr Projection() = default;

  // The projection whose matrix, for row vectors, has `numbers` row by row:
  // m₀₀ m₀₁ m₀₂ m₀₃ m₁₀ ... m₃₃.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Projection FromRows(
      const std::array<T, 16>& numbers) {
    Projection projection;
    projection.numbers_ = numbers;
    return projection;
  }

  // The image of `point`: [x y z 1]·M, divided by its w. Imath's
  // multVecMatrix computes it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<Ndc, T> operator()(
      const Point<From, T>& point) const UMBRA_NONBLOCKING {
    Imath::Vec3<T> image(T{0});
    ToImath().multVecMatrix(imath_internal::ToImath(point), image);
    return imath_internal::FromImath<Point<Ndc, T>>(image);
  }

  // Its 16 numbers, row by row (see FromRows).
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr const std::array<T, 16>& Rows()
      const {
    return numbers_;
  }

  // Whether the two are the same projection, number for number.
  friend constexpr bool operator==(const Projection&,
                                   const Projection&) = default;

 private:
  friend struct imath_internal::Access;

  // The projection that `matrix` is, for row vectors.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Projection FromImath(
      const Imath::Matrix44<T>& matrix) {
    const std::array<T, 16> numbers{
        matrix.x[0][0], matrix.x[0][1], matrix.x[0][2], matrix.x[0][3],  //
        matrix.x[1][0], matrix.x[1][1], matrix.x[1][2], matrix.x[1][3],  //
        matrix.x[2][0], matrix.x[2][1], matrix.x[2][2], matrix.x[2][3],  //
        matrix.x[3][0], matrix.x[3][1], matrix.x[3][2], matrix.x[3][3],
    };
    return FromRows(numbers);
  }
  // Its matrix, as Imath holds it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Matrix44<T> ToImath() const {
    return imath_internal::MatrixOfRows(numbers_,
                                        std::make_index_sequence<16>());
  }

  // Its 16 numbers row by row, laid out as Transform's are (see
  // Transform::numbers_). They are the identity's by default.
  std::array<T, 16> numbers_{
      T{1}, T{0}, T{0}, T{0}, T{0}, T{1}, T{0}, T{0},
      T{0}, T{0}, T{1}, T{0}, T{0}, T{0}, T{0}, T{1},
  };
};

// The projections in single precision, and in double precision, which the
// host computes in.
template <typename From>
using Projectionf = Projection<From, float>;
// See Projectionf.
template <typename From>
using Projectiond = Projection<From, double>;

// `transform`, then `projection`: from the space `transform` starts from
// into NDC. Row vectors compose left to right.
template <typename A, typename B, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Projection<A, T> operator*(
    const Transform<A, B, T>& transform,
    const Projection<B, T>& projection) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Projection<A, T>>(
      imath_internal::ToImath(transform) * imath_internal::ToImath(projection));
}

// The 16 numbers of `projection`, row by row, as U (see
// imath_internal::RowMajor). It is host code.
template <typename U, typename From, typename T>
[[nodiscard]] inline std::array<U, 16> RowMajor(
    const Projection<From, T>& projection) {
  return imath_internal::RowMajor<U>(imath_internal::ToImath(projection));
}

static_assert(values_internal::kLaysOutAs<Projectionf<World>, Imath::M44f>);
static_assert(values_internal::kLaysOutAs<Projectiond<World>, Imath::M44d>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
