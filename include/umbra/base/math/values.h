// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The kinds of geometric value umbra computes with: a Point, a Vector and a
// Normal, and the Direction of include/umbra/base/math/direction.h. Each is
// typed by its coordinate space (include/umbra/base/math/spaces.h) and by its
// scalar, float or double. This file owns what a point, a vector and a normal
// are.
//
// The values hold the numbers of Imath's Vec3, and every operation forwards
// to Imath's own
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). They
// are single-source, so the kernels of the devices compile them for the CPU
// and for CUDA alike. They never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The four kinds are triples of numbers that mean different things. So they
// transform differently (see include/umbra/base/math/transform.h):
//
// - A point is a position, such as where a ray leaves from or where it
//   hits. A point has no length. The difference of two points is a vector.
// - A vector is a displacement, of any length. Examples are the difference
//   of two points, a ray's direction before it is normalized, and a tangent
//   of a surface. A point plus a vector is a point. Two points do not add,
//   since their sum would depend on where the origin is.
// - A direction is a vector of unit length. It is a type of its own, so
//   that a cosine is taken only where the length is 1 (see
//   include/umbra/base/math/direction.h).
// - A normal is the unit vector perpendicular to a surface at a point. A
//   transform does not carry a normal as it carries a vector. So a normal
//   is a type of its own. A normal has unit length by invariant, and is
//   never zero. A sum of normals, before it is normalized, is a vector.
//
// Every operation takes values of one space, and returns a value of that
// space. A value of another space does not compile. Neither does a value of
// a kind for which the algebra has no meaning. Code reads a value's numbers
// by name: x(), y() and z(). Only umbra::base::math reaches a value's Imath
// form, through imath_internal::Access, to forward an operation to Imath.

#pragma once

#include <Imath/ImathFun.h>
#include <Imath/ImathVec.h>

#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

namespace imath_internal {

// The one way to convert between umbra's math types and Imath's. Every type
// keeps its conversions private, and befriends Access. The code of
// `umbra::base::math` reaches Imath's arithmetic through Access. No other
// module names Access, as no other module names Imath (checks/imath.py). The
// bridges of `base/bridge` take umbra's types and read their numbers by name.
struct Access {
  // The value of type `Value` that `held`, an Imath value, holds.
  template <typename Value, typename Held>
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Value From(
      const Held& held) {
    return Value::FromImath(held);
  }
  // `value` as the Imath value it stands for.
  template <typename Value>
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr auto To(const Value& value) {
    return value.ToImath();
  }
};

// See Access::From.
template <typename Value, typename Held>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Value FromImath(const Held& held) {
  return Access::From<Value>(held);
}

// See Access::To.
template <typename Value>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr auto ToImath(const Value& value) {
  return Access::To(value);
}

}  // namespace imath_internal

// A point of `Space`, in meters, of scalar T.
template <typename Space, typename T>
class Point {
 public:
  // The origin of its space.
  constexpr Point() = default;
  // The point of coordinates (`x_coord`, `y_coord`, `z_coord`).
  UMBRA_HOST_DEVICE constexpr Point(T x_coord, T y_coord, T z_coord)
      : x_(x_coord), y_(y_coord), z_(z_coord) {}
  // The point `other`, in the precision of T. The conversion is explicit,
  // and keeps the space.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Point(const Point<Space, U>& other)
      : x_(static_cast<T>(other.x())),
        y_(static_cast<T>(other.y())),
        z_(static_cast<T>(other.z())) {}

  // Its coordinates, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T x() const { return x_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T y() const { return y_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T z() const { return z_; }

  // Whether the two are the same point, coordinate for coordinate.
  friend constexpr bool operator==(const Point&, const Point&) = default;

 private:
  friend struct imath_internal::Access;

  // The point of the coordinates `value` holds.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Point FromImath(
      const Imath::Vec3<T>& value) {
    return {value.x, value.y, value.z};
  }
  // Its coordinates, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec3<T> ToImath() const {
    return {x_, y_, z_};
  }

  // The point's three numbers, laid out as Imath's Vec3 lays them out. The
  // point keeps them as scalars, so that it copies as its bytes. A Vec3
  // does not, since its copy constructor is its own.
  T x_{0};
  // See x_.
  T y_{0};
  // See x_.
  T z_{0};
};

// A vector of `Space`, of any length, of scalar T.
template <typename Space, typename T>
class Vector {
 public:
  // The zero vector.
  constexpr Vector() = default;
  // The vector of components (`x_coord`, `y_coord`, `z_coord`).
  UMBRA_HOST_DEVICE constexpr Vector(T x_coord, T y_coord, T z_coord)
      : x_(x_coord), y_(y_coord), z_(z_coord) {}
  // The vector `other`, in the precision of T. The conversion is explicit,
  // and keeps the space.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Vector(const Vector<Space, U>& other)
      : x_(static_cast<T>(other.x())),
        y_(static_cast<T>(other.y())),
        z_(static_cast<T>(other.z())) {}

  // Its components, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T x() const { return x_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T y() const { return y_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T z() const { return z_; }

  // Whether the two are the same vector, component for component.
  friend constexpr bool operator==(const Vector&, const Vector&) = default;

 private:
  friend struct imath_internal::Access;

  // The vector of the components `value` holds.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Vector FromImath(
      const Imath::Vec3<T>& value) {
    return {value.x, value.y, value.z};
  }
  // Its components, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec3<T> ToImath() const {
    return {x_, y_, z_};
  }

  // The vector's three numbers, laid out as Point's are (see Point::x_).
  T x_{0};
  // See x_.
  T y_{0};
  // See x_.
  T z_{0};
};

// A normal of `Space`, of unit length, of scalar T.
template <typename Space, typename T>
class Normal {
 public:
  // The normal along `vector`: `vector` normalized, as Imath's normalized
  // does it. The zero vector has no direction, and a normal always has unit
  // length. So `vector` is not zero. UMBRA_EXPECTS checks this in a debug
  // build only, as Direction::FromUnit checks its length
  // (docs/adr/0059-invariants-no-type-expresses-are-asserted.md). Where a
  // zero can occur, as on a miss, the caller detects it by other evidence.
  // The caller then makes no normal of it
  // (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Normal Along(
      const Vector<Space, T>& vector) {
    return FromImath(imath_internal::ToImath(vector));
  }
  // The normal `other`, in the precision of T. The conversion is explicit,
  // and keeps the space.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Normal(const Normal<Space, U>& other)
      : Normal(Imath::Vec3<T>(imath_internal::ToImath(other))) {}

  // The same unit vector, as a vector. The conversion is explicit, since a
  // vector does not transform as a normal does.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> AsVector() const {
    return {x_, y_, z_};
  }

  // Whether the two are the same normal, component for component.
  friend constexpr bool operator==(const Normal&, const Normal&) = default;

 private:
  friend struct imath_internal::Access;

  // The normal along `value`, normalized, which is not zero: see Along.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Normal FromImath(
      const Imath::Vec3<T>& value) {
    UMBRA_EXPECTS(value != Imath::Vec3<T>(T{0}),
                  "a normal is made from a vector that is not zero");
    return Normal(value.normalized());
  }
  // Its components, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec3<T> ToImath() const {
    return {x_, y_, z_};
  }
  // Holds `unit`, of unit length.
  UMBRA_HOST_DEVICE constexpr explicit Normal(const Imath::Vec3<T>& unit)
      : x_(unit.x), y_(unit.y), z_(unit.z) {}

  // The normal's three numbers, laid out as Point's are (see Point::x_).
  T x_{0};
  // See x_.
  T y_{0};
  // See x_.
  T z_{0};
};

// The values in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename Space>
using Pointf = Point<Space, float>;
// See Pointf.
template <typename Space>
using Pointd = Point<Space, double>;
// See Pointf.
template <typename Space>
using Vectorf = Vector<Space, float>;
// See Pointf.
template <typename Space>
using Vectord = Vector<Space, double>;
// See Pointf.
template <typename Space>
using Normalf = Normal<Space, float>;
// See Pointf.
template <typename Space>
using Normald = Normal<Space, double>;

// The vector from `tail` to `head`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator-(
    const Point<Space, T>& head,
    const Point<Space, T>& tail) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      imath_internal::ToImath(head) - imath_internal::ToImath(tail));
}

// The point `offset` away from `point`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<Space, T> operator+(
    const Point<Space, T>& point,
    const Vector<Space, T>& offset) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Point<Space, T>>(
      imath_internal::ToImath(point) + imath_internal::ToImath(offset));
}

// The point `offset` back from `point`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<Space, T> operator-(
    const Point<Space, T>& point,
    const Vector<Space, T>& offset) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Point<Space, T>>(
      imath_internal::ToImath(point) - imath_internal::ToImath(offset));
}

// The sum of two vectors.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator+(
    const Vector<Space, T>& left,
    const Vector<Space, T>& right) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      imath_internal::ToImath(left) + imath_internal::ToImath(right));
}

// The difference of two vectors.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator-(
    const Vector<Space, T>& left,
    const Vector<Space, T>& right) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      imath_internal::ToImath(left) - imath_internal::ToImath(right));
}

// The opposite of `vector`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator-(
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      -imath_internal::ToImath(vector));
}

// The opposite of `normal`, which faces the other side of its surface.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Normal<Space, T> operator-(
    const Normal<Space, T>& normal) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Normal<Space, T>>(
      -imath_internal::ToImath(normal));
}

// `vector` scaled by `scale`.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    std::type_identity_t<T> scale,
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      scale * imath_internal::ToImath(vector));
}

// See the scale times a vector.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    const Vector<Space, T>& vector,
    std::type_identity_t<T> scale) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      imath_internal::ToImath(vector) * scale);
}

// The dot product of two vectors: their lengths times the cosine of the
// angle between them. include/umbra/base/math/direction.h gives the cosine
// itself.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Dot(const Vector<Space, T>& left,
                                                const Vector<Space, T>& right)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(left).dot(imath_internal::ToImath(right));
}

// The dot product of a normal and a vector: the vector's length times the
// cosine of its angle with the normal. It is positive on the side the
// normal faces.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Dot(const Normal<Space, T>& normal,
                                                const Vector<Space, T>& vector)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(normal).dot(imath_internal::ToImath(vector));
}

// See the dot product of a normal and a vector.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Dot(const Vector<Space, T>& vector,
                                                const Normal<Space, T>& normal)
    UMBRA_NONBLOCKING {
  return Dot(normal, vector);
}

// The cross product of two vectors. The result is perpendicular to both,
// right-handed, and as long as the area of the parallelogram they span.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> Cross(
    const Vector<Space, T>& left,
    const Vector<Space, T>& right) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Vector<Space, T>>(
      imath_internal::ToImath(left).cross(imath_internal::ToImath(right)));
}

// The length of `vector`, as Imath's length gives it.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Length(
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return imath_internal::ToImath(vector).length();
}

// Whether `point` is at a place: none of its coordinates is infinite or NaN.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(const Pointf<Space>& point)
    UMBRA_NONBLOCKING {
  return IsFinite(point.x()) && IsFinite(point.y()) && IsFinite(point.z());
}

// Whether `vector` has a length: none of its components is infinite or NaN.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsFinite(
    const Vectorf<Space>& vector) UMBRA_NONBLOCKING {
  return IsFinite(vector.x()) && IsFinite(vector.y()) && IsFinite(vector.z());
}

// The point `fraction` of the way from `start` to `end`, along the line
// between them, as Imath's lerp gives it:
//
//   (1 − fraction) · start + fraction · end
//
// This is an affine combination: its weights add up to 1. So the result
// does not depend on where the origin is. For example, a fraction of ½
// gives the midpoint.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Point<Space, T> Lerp(
    const Point<Space, T>& start, const Point<Space, T>& end,
    std::type_identity_t<T> fraction) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Point<Space, T>>(Imath::lerp(
      imath_internal::ToImath(start), imath_internal::ToImath(end), fraction));
}

namespace values_internal {

// Whether `Value` costs nothing over the Imath type `Held` it stands for.
// It holds when `Value` copies as its bytes, lays out as a C struct, and
// has the size and alignment of `Held`. Then an array of `Value` is an
// array of `Held` to a device.
template <typename Value, typename Held>
inline constexpr bool kLaysOutAs =
    std::is_trivially_copyable_v<Value> && std::is_standard_layout_v<Value> &&
    sizeof(Value) == sizeof(Held) && alignof(Value) == alignof(Held);

}  // namespace values_internal

static_assert(values_internal::kLaysOutAs<Pointf<World>, Imath::V3f>);
static_assert(values_internal::kLaysOutAs<Pointd<World>, Imath::V3d>);
static_assert(values_internal::kLaysOutAs<Vectorf<World>, Imath::V3f>);
static_assert(values_internal::kLaysOutAs<Vectord<World>, Imath::V3d>);
static_assert(values_internal::kLaysOutAs<Normalf<World>, Imath::V3f>);
static_assert(values_internal::kLaysOutAs<Normald<World>, Imath::V3d>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
