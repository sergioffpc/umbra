// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Transforms, which carry points, vectors and normals from one coordinate space
// to another (include/umbra/base/math/spaces.h). This file owns what a
// transform is, how it carries a normal, and how much it grows an area.
//
// What a transform is. The points of a chair are given once, in the chair's own
// space. A transform says where the chair stands, how large it is and how it is
// turned. It takes the coordinates of a point in the chair's space, and gives
// its coordinates in the world. It is made of these, in any number and order:
//
//    as it was    translate       scale        rotate       shear
//     ┌───┐           ┌───┐     ┌───────┐        ╱╲          ╱───╱
//     │   │           │   │     │       │       ╱  ╲        ╱   ╱
//     └───┘           └───┘     │       │       ╲  ╱       ╱───╱
//                               └───────┘        ╲╱
//
// A scale stretches or shrinks each axis by a factor. A negative factor
// mirrors. A rotation turns everything about a line through the origin. A shear
// slides each layer over the one below it. Straight lines stay straight, and
// proportions along them stay too: the middle of a line goes to the middle of
// its image. Such a map is called affine.
//
// How it is stored. A transform is known once it is known where the three axes
// and the origin go. It holds four rows: a, b and c are the images of the
// vectors (1, 0, 0), (0, 1, 0) and (0, 0, 1), and t is the image of the origin.
// The vector (2, 3, 4) is 2 steps along x, 3 along y and 4 along z. So its
// image is 2 times a, plus 3 times b, plus 4 times c. The point (2, 3, 4) is
// reached by that same move from the origin. Its image is the same sum, plus t.
//
// Points and vectors differ here. A vector is a move, which does not say from
// where (include/umbra/base/math/values.h), so its image leaves t out. Take a
// scale by 2, then a translation by 10 m along x. The point (1, 1, 1) goes to
// (12, 2, 2), and the vector (1, 1, 1) to (2, 2, 2).
//
// The matrix. The rows a, b and c form a table of 3 × 3 numbers, the linear
// part A, which has no unit. t is in meters. Imath holds the four rows as a
// matrix M of 4 × 4 numbers, whose last column is always 0, 0, 0, 1:
//
//       | a_x a_y a_z 0 |
//   M = | b_x b_y b_z 0 |       point:   p' = p·A + t
//       | c_x c_y c_z 0 |       vector:  v' = v·A
//       | t_x t_y t_z 1 |
//
// A point is then a row [x y z 1], and a vector is a row [x y z 0], whose 0
// leaves t out, as Imath's multDirMatrix does. Some books use columns. umbra
// always uses rows, which its comments call "for row vectors".
//
// One transform after another. A product applies its left side first. So object
// to world, times world to camera, is object to camera. Transforms that do not
// join up do not compile.
//
// Normals. A normal is at a right angle to its surface
// (include/umbra/base/math/values.h). Carried as a vector, it does not always
// stay so. Here a slope is seen from the side. n is the normal that is right,
// and w is the old normal carried as a vector:
//
//     before                          stretched to twice the width
//
//    n               ╱         w           n                   ╱
//      n           ╱               w        n              ╱
//        n       ╱                     w     n         ╱
//          n   ╱                           w  n    ╱
//            ●                                 ●
//
// The surface is flatter, so its normal must be more upright, but w leans over.
// Two vectors are at a right angle when their dot product is 0
// (include/umbra/base/math/direction.h):
//
//                             surface       normal        dot product
//   before                    (1, 1, 0)     (−1, 1, 0)    −1 + 1 = 0
//   normal as a vector        (2, 1, 0)     (−2, 1, 0)    −4 + 1 = −3
//   normal by its own rule    (2, 1, 0)     (−½, 1, 0)    −1 + 1 = 0
//
// The rule for normals. The x axis is the normal of the plane that holds the y
// and z axes. The transform carries that plane to the one that holds b and c.
// The normal of that plane is the cross product b×c, which is at a right angle
// to both (include/umbra/base/math/values.h). In the same way, the normal y
// goes to c×a, and z to a×b. Any other normal is a mix of the three axes, and
// goes to the same mix of these three:
//
//   n' = n_x·(b×c) + n_y·(c×a) + n_z·(a×b),   then brought to length 1
//
// The rows b×c, c×a and a×b are the cofactor matrix of A, cof A. Books often
// use the inverse transpose, (A⁻¹)ᵀ, which is cof A divided by the determinant
// of A (see Volumes, below). cof A takes no division, and works when A flattens
// space onto a plane and has no inverse. It gives zero only for a surface that
// A flattens to a line or a point.
//
// A rotation stretches nothing, so under it a normal goes where a vector would.
// When the transform mirrors, the image of a normal points to the other side of
// the surface. Code that has to know the side turns it back (EmittingSide in
// include/umbra/render/backend/light/emitter.h).
//
// Rays. As proportions along a line stay, a hit at t along a ray in an object's
// or a light's space is the hit at the same t in the world, if nothing brings
// the ray's direction to length 1 in between (include/umbra/base/math/ray.h).
//
// Volumes. A transform grows every volume by one factor, the size of the
// determinant of A, det A, a single number computed from the nine of A. A scale
// by 2, 3 and 4 has the determinant 2·3·4 = 24. The determinant is negative
// when the transform mirrors, and 0 when it flattens space.
//
// Areas. How much an area grows depends on which way it faces. Under a scale by
// 2, 3 and 4, a square that faces z has its sides along x and y, and grows by
// 6. One that faces x grows by 3·4 = 12.
// The length of the cross product a×b is the area between a and b, which is the
// image of a square that faces z. So the length of a normal's image, before it
// is brought to length 1, is the factor for an area with that normal:
//
//   area scale = |n_x·(b×c) + n_y·(c×a) + n_z·(a×b)|
//
// Cones of directions. A solid angle is how much of all directions a thing
// covers, seen from a point (include/umbra/render/backend/density/density.h). A
// small one is a narrow cone. A stretch by 2 along z changes cones like this:
//
// - A cone about z becomes twice as long, and its base stays as large. A thing
//   twice as far away covers ¼ of the solid angle, so the factor is ¼.
// - A cone about x stays as long, with a base twice as high: the factor is 2.
//
// The volume of a thin slice across the cone, at a distance r from its tip, is
// the solid angle, times r², times the thickness. The transform grows lengths
// along the cone's direction ω by |ω·A|, which counts twice for r² and once for
// the thickness. The whole volume grows by |det A|, and the solid angle by what
// is left:
//
//   solid angle scale = |det A| / |ω·A|³
//
// About z, that is 2/2³ = ¼. A scale by the same s along every axis gives s³/s³
// = 1: a thing twice as large and twice as far away looks the same.
//
// A density, which is per unit of area or of solid angle, is divided by such a
// factor, its Jacobian (include/umbra/render/backend/density/density.h).
//
// In the code. A Transform is typed by its two spaces. It holds the numbers of
// Imath's Matrix44, and forwards to Imath's operations
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). It is
// single-source (include/umbra/base/core/single_source.h), and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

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
// Vec3 * Matrix44, also divide by w, the product of the point's row with the
// last column of the matrix. An affine transform's w is 1, and only up to
// rounding once its numbers are interpolated. So the division would cost time
// and add an error. A projection needs it, and gives a wrong point here.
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

// `value` as T, without a cast when it is a T already. A narrowing cast,
// double to float, is explicit.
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
  // The identity's matrix. Between two spaces, it is a value to assign over.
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
  // The rotation by the Euler angles `x_angle`, `y_angle` and `z_angle`: three
  // turns, one after another, about X, then Y, then Z. Imath's setEulerAngles
  // builds it. It is host code.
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
  // box holds more than the images of the points in `box`
  // (include/umbra/base/math/box.h).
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

// The transform `fraction` of the way from `start`, at 0, to `end`, at 1, each
// of its 16 numbers interpolated by Imath's lerp. It is exact for a transform
// that only translates. Between two that turn, it shrinks what it carries, and
// include/umbra/base/math/decomposition.h blends those instead.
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

// The determinant of `transform`, by Imath's. Its size is the factor by which
// `transform` grows volumes. It is negative where `transform` mirrors, and 0
// where `transform` flattens space, and so has no inverse.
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

// The factor by which `transform`, which has an inverse, grows a small solid
// angle about `direction`: |det A| / |ω·A|³. It is always positive. It is 1 for
// a turn, a mirror, or a scale by the same factor along every axis.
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
