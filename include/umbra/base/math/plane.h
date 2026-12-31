// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Points and vectors in two dimensions, for places on the image and on the
// lens. They follow the same rules as the ones in three dimensions, which
// include/umbra/base/math/values.h explains: a point is a position, a vector is
// a move, and two points do not add.
//
// Four planes. A ray of the camera takes values in four flat spaces
// (include/umbra/base/math/spaces.h). Each has a tag:
//
// - UnitSquare. A pair of uniform numbers starts out in the unit square
//   (include/umbra/base/quantity/uniform_number.h). UniformX and UniformY give
//   each of them alone.
// - Lens. One such pair becomes a point of the lens, by the concentric mapping.
//   The ray leaves from there.
// - Raster. Another pair becomes an offset from the center of a pixel, in
//   pixels, by the pixel filter.
// - Screen. The pixel's center and that offset together give a point of the
//   screen window, which says where the ray goes.
//
// The mistake this prevents. All four are pairs of numbers. An offset of half a
// pixel, added to a point of the screen window, would move the ray by far more
// than a pixel, since the window's numbers are not in pixels. With the tags,
// that sum does not compile.
//
// Pixels. A pixel is a square, one unit wide, in raster space. Its column and
// its row are a point in integers, which is also the pixel's top left corner:
//
//      0   1   2   3   x, the column
//    0 ┌───┬───┬───┬──▶
//      │   │   │   │
//    1 ├───┼───●───┤       ● is the point (2, 1). It names the pixel
//      │   │   │ × │         whose center × is at (2½, 1½).
//    2 ├───┴───┴───┘
//      ▼
//      y, the row
//
// Columns and rows may be negative, in a window that shows more than the image
// (an overscan). The size of an image tile, a square of pixels, is a vector in
// integers.
//
// A pair of numbers that is not geometry, such as the chromaticity of a color,
// is not one of these types. It has a type of its own in its own module.
//
// In the code. The values are typed by their space and their scalar. They hold
// the numbers of Imath's Vec2, and forward to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). They are
// single-source (include/umbra/base/core/single_source.h), and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <Imath/ImathVec.h>

#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/uniform_number.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// A point of the plane `Space`, of scalar T.
template <typename Space, typename T>
class Point2 {
 public:
  // The origin of its plane.
  constexpr Point2() = default;
  // The point of coordinates (`x_coord`, `y_coord`).
  UMBRA_HOST_DEVICE constexpr Point2(T x_coord, T y_coord)
      : x_(x_coord), y_(y_coord) {}

  // Its coordinates, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T x() const { return x_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T y() const { return y_; }

  // Whether the two are the same point, coordinate for coordinate.
  friend constexpr bool operator==(const Point2&, const Point2&) = default;

 private:
  friend struct imath_internal::Access;

  // The point of the coordinates `value` holds.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Point2 FromImath(
      const Imath::Vec2<T>& value) {
    return {value.x, value.y};
  }
  // Its coordinates, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec2<T> ToImath() const {
    return {x_, y_};
  }

  // Its two numbers, laid out as Imath's Vec2 lays them out (see
  // Point::x_).
  T x_{0};
  // See x_.
  T y_{0};
};

// A vector of the plane `Space`, of any length, of scalar T.
template <typename Space, typename T>
class Vector2 {
 public:
  // The zero vector.
  constexpr Vector2() = default;
  // The vector of components (`x_coord`, `y_coord`).
  UMBRA_HOST_DEVICE constexpr Vector2(T x_coord, T y_coord)
      : x_(x_coord), y_(y_coord) {}

  // Its components, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T x() const { return x_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T y() const { return y_; }

  // Whether the two are the same vector, component for component.
  friend constexpr bool operator==(const Vector2&, const Vector2&) = default;

 private:
  friend struct imath_internal::Access;

  // The vector of the components `value` holds.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Vector2 FromImath(
      const Imath::Vec2<T>& value) {
    return {value.x, value.y};
  }
  // Its components, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec2<T> ToImath() const {
    return {x_, y_};
  }

  // Its two numbers, laid out as Point2's are.
  T x_{0};
  // See x_.
  T y_{0};
};

// The 2D values in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename Space>
using Point2f = Point2<Space, float>;
// See Point2f.
template <typename Space>
using Point2d = Point2<Space, double>;
// See Point2f.
template <typename Space>
using Vector2f = Vector2<Space, float>;
// See Point2f.
template <typename Space>
using Vector2d = Vector2<Space, double>;
// The 2D values in integers, for whole pixels: a pixel's column and row, and
// a size in pixels.
template <typename Space>
using Point2i = Point2<Space, std::int32_t>;
// See Point2i.
template <typename Space>
using Vector2i = Vector2<Space, std::int32_t>;

// The vector from `tail` to `head`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector2<Space, T> operator-(
    const Point2<Space, T>& head,
    const Point2<Space, T>& tail) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector2<Space, T>>(
      imath_internal::ToImath(head) - imath_internal::ToImath(tail));
}

// The point `offset` away from `point`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point2<Space, T> operator+(
    const Point2<Space, T>& point,
    const Vector2<Space, T>& offset) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Point2<Space, T>>(
      imath_internal::ToImath(point) + imath_internal::ToImath(offset));
}

// The sum of two vectors.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector2<Space, T> operator+(
    const Vector2<Space, T>& left,
    const Vector2<Space, T>& right) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector2<Space, T>>(
      imath_internal::ToImath(left) + imath_internal::ToImath(right));
}

// `vector` scaled by `scale`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector2<Space, T> operator*(
    std::type_identity_t<T> scale,
    const Vector2<Space, T>& vector) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector2<Space, T>>(
      scale * imath_internal::ToImath(vector));
}

// The length of `vector`, as Imath's length gives it.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Length(
    const Vector2<Space, T>& vector) UMBRA_NONBLOCKING {
  return imath_internal::ToImath(vector).length();
}

// Whether `point` lies within the unit square, edges included. Two uniform
// numbers always do.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsWithinUnit(
    const Point2f<UnitSquare>& point) UMBRA_NONBLOCKING {
  return IsWithinUnit(point.x()) && IsWithinUnit(point.y());
}

// The first of the two uniform numbers of `point`, its x, for a draw that
// takes one alone (include/umbra/base/quantity/uniform_number.h).
UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::UniformNumber UniformX(
    const Point2f<UnitSquare>& point) UMBRA_NONBLOCKING {
  return quantity::UniformNumber(point.x());
}

// The second of the two uniform numbers of `point`, its y (see UniformX).
UMBRA_HOST_DEVICE [[nodiscard]] constexpr quantity::UniformNumber UniformY(
    const Point2f<UnitSquare>& point) UMBRA_NONBLOCKING {
  return quantity::UniformNumber(point.y());
}

static_assert(values_internal::kLaysOutAs<Point2f<Raster>, Imath::V2f>);
static_assert(values_internal::kLaysOutAs<Point2d<Raster>, Imath::V2d>);
static_assert(values_internal::kLaysOutAs<Vector2f<Raster>, Imath::V2f>);
static_assert(values_internal::kLaysOutAs<Vector2d<Raster>, Imath::V2d>);
static_assert(values_internal::kLaysOutAs<Point2i<Raster>, Imath::V2i>);
static_assert(values_internal::kLaysOutAs<Vector2i<Raster>, Imath::V2i>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
