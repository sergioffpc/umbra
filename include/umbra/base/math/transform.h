// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Transforms between coordinate spaces (include/umbra/base/math/spaces.h). A
// Transform is an affine transform, typed by the space it starts from and
// the space it gives. It carries a point, a vector, a direction or a normal
// of the one space into the other (include/umbra/base/math/values.h). This file
// owns the theory of affine transforms and of normals.
//
// A Transform holds the numbers of Imath's Matrix44, and forwards to
// Imath's operations. It is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Row vectors. Every transform in umbra is affine and for row vectors. A
// point p = (x, y, z), in meters, is the row [x y z 1] in homogeneous
// coordinates. Its image by the 4×4 matrix M is the product [x y z 1]·M. An
// affine M has this block form:
//
//   M = | A  0 |
//       | t  1 |
//
// A is the 3×3 linear part: rotation, scale and shear, unitless. t is the
// translation, a row of three lengths in meters. The last column is
// (0, 0, 0, 1)ᵀ. So:
//
//   point:  p' = p·A + t
//   vector: v' = v·A
//
// For example, a translation by t = (2, 0, 0) with A the identity moves
// the point (1, 1, 1) to (3, 1, 1). It leaves the vector (1, 1, 1) as it
// is.
//
// Vectors and directions. A vector v is a direction, or the difference of
// two points. It is the row [v 0]. Its w of 0 drops the translation, as
// Imath's multDirMatrix computes. A direction transforms as a vector. Its
// image v·A is a vector of any length, since A may scale it. The image has
// unit length only where A keeps lengths.
//
// Composition. The matrix multiplies on the right. So transforms compose
// left to right: p·M₁·M₂ applies M₁ first. An object-to-world transform is
// the object's own transform times its parent's. A Transform<A, B> times a
// Transform<B, C> is a Transform<A, C>.
//
// Normals. A normal n is not a vector of that kind. A normal is defined by
// being perpendicular to every tangent v of its surface: n·vᵀ = 0. That must
// still hold after the transform, for every tangent v:
//
//   n'·(v·A)ᵀ = n'·Aᵀ·vᵀ = 0
//
// This holds when n'·Aᵀ ∝ n, so n' ∝ n·(A⁻¹)ᵀ. That is the inverse
// transpose of the linear part. For a rotation, (A⁻¹)ᵀ = A, and a normal
// transforms as a vector. For a non-uniform scale it does not. There, v·A
// would tilt the normal off its surface. For example, scale x by 2. The
// tangent (1, 1, 0) becomes (2, 1, 0). The normal (1, −1, 0), carried as a
// vector, becomes (2, −1, 0), which is not perpendicular to (2, 1, 0). The
// inverse transpose gives (½, −1, 0), which is.
//
// The cofactor matrix. Only the direction of a normal matters. So umbra
// carries a normal by the cofactor matrix of A, then renormalizes it. The
// cofactor matrix is (A⁻¹)ᵀ times det A. For A with rows a, b and c, the
// cofactor matrix's rows are b×c, c×a and a×b. So the image of the normal
// is three cross products, with no division:
//
//   n_x·(b×c) + n_y·(c×a) + n_z·(a×b)
//
// The image stays defined where A has no inverse. A transform that
// flattens space onto a plane (rank 2) still gives that plane's normal. The
// cofactor matrix is zero only for a linear part of rank ≤ 1. Such a part
// flattens space to a line or a point, and the normal becomes zero too.
// Renormalizing loses the scale of det A, and its sign when A mirrors.
//
// Rays. An affine transform keeps ratios along a line. The point at a
// fraction s of the way from a to b maps to the point at the fraction s of
// the way from a' to b'. So a ray o + t·d maps to o' + t·d' with the same
// t. Take a hit found at t in an object's or a light's space. It is the hit
// at the same t in the world, provided nothing renormalizes the direction
// in between (see include/umbra/render/backend/light/light_shapes.h).
//
// Areas and solid angles. A scale changes them. A quantity given per unit
// of either, such as a density (see
// include/umbra/render/backend/density/density.h), changes by the factor they
// grow by. That factor is the Jacobian of the map. A volume grows by |det A|
// everywhere. Areas and solid angles depend on which way they face:
//
// - Area. Take a small parallelogram of a surface of unit normal n, spanned
//   by u and v. Its vector area is u × v = |u × v| n. Its image is spanned
//   by u·A and v·A, with the vector area (u·A) × (v·A). That is the
//   cofactor matrix's image of u × v. So the area grows by |n·cof A|, the
//   length the cofactor matrix gives to n. This is the length of a normal's
//   image before renormalizing.
// - Solid angle. Take the directions within a small solid angle dω about
//   the unit direction ω. At a distance r, they reach a volume r² dω dr.
//   The map takes that volume to a distance r |ω·A|. There the volume is
//   (r |ω·A|)² dω' |ω·A| dr. It is also |det A| times the first volume. So
//   dω' = dω |det A| / |ω·A|³.
//
// For example, a uniform scale by s grows an area by s², whatever its
// normal. It grows a solid angle by s³/s³ = 1: directions do not see it.

#pragma once

#include <Imath/ImathBoxAlgo.h>
#include <Imath/ImathFun.h>
#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <span>
#include <type_traits>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// The operations on Imath's own types that Imath has no function for.
// Transform and Projection forward to them.
namespace imath_internal {

// The image p·A + t of the point `point` by the affine transform
// `transform`: its linear part, then its translation. The result is in the
// units of the translation, meters for every transform of render data.
//
// Imath has no such function. Its point transforms, multVecMatrix and
// Vec3 * Matrix44, divide by w, the product with the last column. An
// affine transform makes w equal 1 only up to rounding, once its numbers
// are interpolated. The division also costs time for each point. A
// projection, whose last column is not (0, 0, 0, 1)ᵀ, gives a wrong point
// here.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Vec3<T> TransformPoint(
    const Imath::Matrix44<T>& transform,
    const Imath::Vec3<T>& point) UMBRA_NONBLOCKING {
  Imath::Vec3<T> image(T{0});
  transform.multDirMatrix(point, image);
  return image + transform.translation();
}

// The image of `normal` by the cofactor matrix of the linear part of the
// affine transform `transform`. The image keeps the length the matrix gives
// it. That length is the factor by which an area of that normal grows.
// Imath has no such function.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Vec3<T> TransformByCofactors(
    const Imath::Matrix44<T>& transform,
    const Imath::Vec3<T>& normal) UMBRA_NONBLOCKING {
  // The rows a, b and c of the linear part.
  const Imath::Vec3<T> row_a(transform.x[0][0], transform.x[0][1],
                             transform.x[0][2]);
  const Imath::Vec3<T> row_b(transform.x[1][0], transform.x[1][1],
                             transform.x[1][2]);
  const Imath::Vec3<T> row_c(transform.x[2][0], transform.x[2][1],
                             transform.x[2][2]);
  return (normal.x * row_b.cross(row_c)) + (normal.y * row_c.cross(row_a)) +
         (normal.z * row_a.cross(row_b));
}

// The image of the normal `normal` by the affine transform `transform`: by
// the cofactor matrix of its linear part, renormalized.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Vec3<T> TransformNormal(
    const Imath::Matrix44<T>& transform,
    const Imath::Vec3<T>& normal) UMBRA_NONBLOCKING {
  return TransformByCofactors(transform, normal).normalized();
}

// `value` as T. When `value` is a T already, it returns `value`, so no cast
// appears where none is needed. A narrowing cast, double to float, is
// explicit.
template <typename T, typename S>
[[nodiscard]] constexpr T Converted(S value) {
  if constexpr (std::is_same_v<T, S>) {
    return value;
  } else {
    return static_cast<T>(value);
  }
}

// The 16 numbers of `matrix`, row by row, as T: m₀₀ m₀₁ m₀₂ m₀₃ m₁₀ ... m₃₃.
// The translation sits at indices 12 to 14. Three consumers read them:
//
// - Embree. The same 16 numbers are Mᵀ, the matrix for column vectors, read
//   column by column. Embree takes that as RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR.
// - OptiX. Its 3×4 instance transform for column vectors is the transpose
//   of the first three columns.
// - OpenEXR. The worldToNDC header attribute is for row vectors, and takes
//   the numbers as they are.
//
// It is host code, since it uses at(), which device code lacks.
template <typename T, typename S>
[[nodiscard]] inline std::array<T, 16> RowMajor(
    const Imath::Matrix44<S>& matrix) {
  std::array<T, 16> numbers{};
  std::size_t index = 0;
  for (const auto& row : std::span(matrix.x)) {
    for (const S value : std::span(row)) {
      numbers.at(index) = Converted<T>(value);
      ++index;
    }
  }
  return numbers;
}

// The matrix whose numbers, row by row, are `numbers`.
template <typename T, std::size_t... Index>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Matrix44<T> MatrixOfRows(
    const std::array<T, 16>& numbers,
    std::index_sequence<Index...> /*indices*/) {
  return Imath::Matrix44<T>(std::get<Index>(numbers)...);
}

}  // namespace imath_internal

// An affine transform from the space `From` to the space `To`, for row
// vectors, of scalar T. It holds exactly the numbers of its matrix, and
// keeps no inverse beside them.
template <typename From, typename To, typename T>
class Transform {
 public:
  // The identity's matrix. It is the identity of a space to itself. For a
  // transform between two spaces, it is a value to assign over.
  constexpr Transform() = default;

  // The transform `other`, in the precision of T. The conversion is
  // explicit, and keeps the spaces.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Transform(
      const Transform<From, To, U>& other)
      : Transform(Imath::Matrix44<T>(imath_internal::ToImath(other))) {}

  // The transform whose matrix, for row vectors, has `numbers` row by row:
  // m₀₀ m₀₁ m₀₂ m₀₃ m₁₀ ... m₃₃. The translation sits at indices 12 to 14.
  // The transform is affine: its last column (indices 3, 7, 11 and 15) is
  // (0, 0, 0, 1)ᵀ.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Transform FromRows(
      const std::array<T, 16>& numbers) {
    Transform transform;
    transform.numbers_ = numbers;
    return transform;
  }
  // The translation by (`x_offset`, `y_offset`, `z_offset`), in meters:
  // the identity with the offset in its last row.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Transform Translation(
      T x_offset, T y_offset, T z_offset) {
    const std::array<T, 16> numbers{
        T{1},     T{0},     T{0},     T{0},  //
        T{0},     T{1},     T{0},     T{0},  //
        T{0},     T{0},     T{1},     T{0},  //
        x_offset, y_offset, z_offset, T{1},
    };
    return FromRows(numbers);
  }
  // The scale by `x_factor`, `y_factor` and `z_factor` along the three
  // axes, unitless: diag(x, y, z, 1).
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Transform Scaling(
      T x_factor, T y_factor, T z_factor) {
    const std::array<T, 16> numbers{
        x_factor, T{0},     T{0},     T{0},  //
        T{0},     y_factor, T{0},     T{0},  //
        T{0},     T{0},     z_factor, T{0},  //
        T{0},     T{0},     T{0},     T{1},
    };
    return FromRows(numbers);
  }
  // The rotation by the Euler angles `x_angle`, `y_angle` and `z_angle`. It
  // turns about X, then Y, then Z, as Imath's setEulerAngles builds it. It
  // is host code.
  [[nodiscard]] static Transform EulerRotation(quantity::Radians<T> x_angle,
                                               quantity::Radians<T> y_angle,
                                               quantity::Radians<T> z_angle) {
    Imath::Matrix44<T> matrix;
    matrix.setEulerAngles(
        Imath::Vec3<T>(x_angle.Value(), y_angle.Value(), z_angle.Value()));
    return Transform(matrix);
  }

  // The image of `point`: p·A + t.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<To, T> operator()(
      const Point<From, T>& point) const UMBRA_NONBLOCKING {
    return imath_internal::FromImath<Point<To, T>>(
        imath_internal::TransformPoint(ToImath(),
                                       imath_internal::ToImath(point)));
  }
  // The image of `vector`: v·A, by Imath's multDirMatrix.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<To, T> operator()(
      const Vector<From, T>& vector) const UMBRA_NONBLOCKING {
    Imath::Vec3<T> image(T{0});
    ToImath().multDirMatrix(imath_internal::ToImath(vector), image);
    return imath_internal::FromImath<Vector<To, T>>(image);
  }
  // The image of `direction`: v·A. It is a vector, not a direction, since A
  // may scale it. Normalized again (see Normalized), it gives back a
  // direction and the length A gave it. Distances along a ray grow by that
  // length.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<To, T> operator()(
      const Direction<From, T>& direction) const UMBRA_NONBLOCKING {
    return (*this)(direction.AsVector());
  }
  // The image of `normal`: by the cofactor matrix of the linear part,
  // renormalized.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Normal<To, T> operator()(
      const Normal<From, T>& normal) const UMBRA_NONBLOCKING {
    return imath_internal::FromImath<Normal<To, T>>(
        imath_internal::TransformNormal(ToImath(),
                                        imath_internal::ToImath(normal)));
  }

  // The image of `box`: the box that bounds the images of its eight
  // corners, by Imath's affineTransform. Where the transform turns, this
  // box may be larger than the box of the images of the points in `box`.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Box<To, T> operator()(
      const Box<From, T>& box) const UMBRA_NONBLOCKING {
    return imath_internal::FromImath<Box<To, T>>(
        Imath::affineTransform(imath_internal::ToImath(box), ToImath()));
  }

  // Its 16 numbers, row by row (see FromRows).
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr const std::array<T, 16>& Rows()
      const {
    return numbers_;
  }

  // Whether the two are the same transform, number for number.
  friend constexpr bool operator==(const Transform&,
                                   const Transform&) = default;

 private:
  friend struct imath_internal::Access;

  // The transform that `matrix` is, for row vectors. `matrix` is affine:
  // its last column is (0, 0, 0, 1)ᵀ.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Transform FromImath(
      const Imath::Matrix44<T>& matrix) {
    return Transform(matrix);
  }
  // Its matrix, as Imath holds it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Matrix44<T> ToImath() const {
    return imath_internal::MatrixOfRows(numbers_,
                                        std::make_index_sequence<16>());
  }

  // Holds the numbers of `matrix`.
  UMBRA_HOST_DEVICE constexpr explicit Transform(
      const Imath::Matrix44<T>& matrix)
      : numbers_{
            matrix.x[0][0], matrix.x[0][1], matrix.x[0][2], matrix.x[0][3],
            matrix.x[1][0], matrix.x[1][1], matrix.x[1][2], matrix.x[1][3],
            matrix.x[2][0], matrix.x[2][1], matrix.x[2][2], matrix.x[2][3],
            matrix.x[3][0], matrix.x[3][1], matrix.x[3][2], matrix.x[3][3],
        } {}

  // Its 16 numbers row by row, laid out as Imath's Matrix44 lays them out.
  // The transform keeps them as an array of scalars, so that it copies as
  // its bytes. A Matrix44 does not, since its copy constructor is its own.
  // The numbers are the identity's by default.
  std::array<T, 16> numbers_{
      T{1}, T{0}, T{0}, T{0}, T{0}, T{1}, T{0}, T{0},
      T{0}, T{0}, T{1}, T{0}, T{0}, T{0}, T{0}, T{1},
  };
};

// The transforms in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename From, typename To>
using Transformf = Transform<From, To, float>;
// See Transformf.
template <typename From, typename To>
using Transformd = Transform<From, To, double>;

// `first`, then `second`: from the space `first` starts from to the space
// `second` gives. Row vectors compose left to right.
template <typename A, typename B, typename C, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Transform<A, C, T> operator*(
    const Transform<A, B, T>& first,
    const Transform<B, C, T>& second) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Transform<A, C, T>>(
      imath_internal::ToImath(first) * imath_internal::ToImath(second));
}

// The inverse of `transform`, back from the space it gives to the space it
// starts from. Imath's non-throwing inverse computes it. When `transform`
// has no inverse, the result is the identity's matrix.
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Transform<To, From, T> Inverse(
    const Transform<From, To, T>& transform) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Transform<To, From, T>>(
      imath_internal::ToImath(transform).inverse());
}

// The linear interpolation of the 16 numbers of `start` and `end`, by
// Imath's lerp. `fraction` runs from 0 at `start` to 1 at `end`. The result
// is exact for a transform that translates. For one that turns, the result
// is no longer a rotation (include/umbra/base/math/decomposition.h interpolates
// those).
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Transform<From, To, T> Lerp(
    const Transform<From, To, T>& start, const Transform<From, To, T>& end,
    std::type_identity_t<T> fraction) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Transform<From, To, T>>(Imath::lerp(
      imath_internal::ToImath(start), imath_internal::ToImath(end), fraction));
}

// The 16 numbers of `transform`, row by row, as U (see
// imath_internal::RowMajor). It is host code.
template <typename U, typename From, typename To, typename T>
[[nodiscard]] inline std::array<U, 16> RowMajor(
    const Transform<From, To, T>& transform) {
  return imath_internal::RowMajor<U>(imath_internal::ToImath(transform));
}

// The determinant of `transform`'s matrix, by Imath's. It equals the
// determinant of the linear part, since the last column is (0, 0, 0, 1)ᵀ.
// It is the factor by which `transform` scales volumes. It is negative where
// `transform` mirrors, and 0 where `transform` has no inverse.
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Determinant(
    const Transform<From, To, T>& transform) UMBRA_NONBLOCKING {
  return imath_internal::ToImath(transform).determinant();
}

// The factor by which `transform` grows the area of a small piece of a
// surface of normal `normal`: |n·cof A|. It is never negative. It is 0
// where `transform` flattens the piece to a line or a point.
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T AreaScale(
    const Transform<From, To, T>& transform,
    const Normal<From, T>& normal) UMBRA_NONBLOCKING {
  return imath_internal::TransformByCofactors(
             imath_internal::ToImath(transform),
             imath_internal::ToImath(normal))
      .length();
}

// The factor by which `transform` grows a small solid angle about
// `direction`: |det A| / |ω·A|³. `transform` has an inverse. The factor is
// always positive. It is 1 where the linear part only turns, mirrors or
// scales uniformly.
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T SteradianScale(
    const Transform<From, To, T>& transform,
    const Direction<From, T>& direction) UMBRA_NONBLOCKING {
  const T stretch = Length(transform(direction));
  return std::fabs(Determinant(transform)) / (stretch * stretch * stretch);
}

static_assert(
    values_internal::kLaysOutAs<Transformf<Object, World>, Imath::M44f>);
static_assert(
    values_internal::kLaysOutAs<Transformd<Object, World>, Imath::M44d>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
