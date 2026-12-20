// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The values of a plane: 2D points and vectors. They are typed by their
// space and their scalar, as the 3D values of include/umbra/base/math/values.h
// are. The space is Screen, Raster, Lens or UnitSquare
// (include/umbra/base/math/spaces.h). They hold the numbers of Imath's Vec2,
// and forward to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). They are
// single-source, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The camera computes in four planes:
//
// - A uniform sample lies in the unit square.
// - The concentric mapping takes the sample to a point of the lens's unit
//   disk.
// - The pixel filter takes the sample to an offset in raster space, in
//   pixels.
// - A pixel's sample lands on a point of the screen window.
//
// A pixel is a point of raster space in integers: its column and its row,
// which name the pixel's top left corner. A column or a row may be negative
// in a window that overscans the image. A tile of pixels has a size in
// raster space, a vector in integers.
//
// As in 3D, a point is a position, and a vector is a displacement. The
// difference of two points is a vector. A point plus a vector is a point.
// Two points do not add. A value of one plane does not mix with a value of
// another, and the tags exist to prevent that mistake. For example, adding
// a raster offset in pixels to a unitless screen point does not compile.
//
// 2D values that are not geometry, such as a color's chromaticity, are not
// these types. They are types of their own in their modules.

#pragma once

#include <Imath/ImathVec.h>

#include <cstdint>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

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

static_assert(values_internal::kLaysOutAs<Point2f<Raster>, Imath::V2f>);
static_assert(values_internal::kLaysOutAs<Point2d<Raster>, Imath::V2d>);
static_assert(values_internal::kLaysOutAs<Vector2f<Raster>, Imath::V2f>);
static_assert(values_internal::kLaysOutAs<Vector2d<Raster>, Imath::V2d>);
static_assert(values_internal::kLaysOutAs<Point2i<Raster>, Imath::V2i>);
static_assert(values_internal::kLaysOutAs<Vector2i<Raster>, Imath::V2i>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
