// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The values that geometry is made of: a Point, a Vector and a Normal. This
// file owns what the three are, and what interpolation is. A Direction is a
// vector of length 1 (include/umbra/base/math/direction.h).
//
// Each value is three numbers, one for each axis of a coordinate space
// (include/umbra/base/math/spaces.h). What they mean differs from kind to kind,
// and so does what may be done with them.
//
// Points. A point is a position, such as the place where a ray meets a wall.
// Its three numbers say how to get there from the origin.
//
// Vectors. A vector is a move: so far along x, so far along y, so far along z.
// It says how far to go and which way. It does not say from where. The numbers
// of the move from a point A to a point B are B's coordinates minus A's. From
// A = (1, 2, 0) to B = (4, 6, 0), the vector is (3, 4, 0):
//
//      y
//      ▲
//    6 ┤                      ● B
//    5 ┤                  ╱   ·
//    4 ┤              ╱       · 4 up
//    3 ┤           ╱          ·
//    2 ┤       ● · · · · · · ··
//      │       A   3 along
//      └───────┬────┬────┬────┬───▶ x
//              1    2    3    4
//
// The length of a vector is how far the move goes, in a straight line.
// Pythagoras gives it: the length of (3, 4, 0) is √(3² + 4² + 0²) = 5.
//
// Points and vectors differ. Suppose the origin lies 10 m further to the left.
// A is then (11, 2, 0) and B is (14, 6, 0): both points have new coordinates.
// But the move from A to B is (3, 4, 0), as before. A point depends on the
// origin, and a vector does not. That decides which sums have a meaning:
//
// - A point minus a point is a vector: the move from the second to the first.
// - A point plus a vector is a point: the one that the move ends at.
// - A vector plus a vector is a vector: one move, then the other.
// - A number times a vector is a vector: the same move, that many times as far.
//   A negative number turns the move around.
// - A point plus a point has no meaning. With the first origin, A + B is
//   (5, 8, 0). With the second it is (25, 8, 0), and the first origin calls
//   that same place (15, 8, 0). So the sum names no place.
//
// Normals. A normal says which way a surface faces at one point. It is a vector
// of length 1 that points straight away from the surface. "Straight away" means
// at a right angle to every move along the surface. A move along the surface at
// that point is a vector called a tangent:
//
//               ▲ normal
//               │
//               │
//   ────────────●────────────▶ tangent    (a surface, seen from the side)
//
// A flat floor has the same normal everywhere. A ball has another one at each
// point. How a surface faces decides how much light it catches, so the renderer
// needs the normal at each point that light meets.
//
// Why a normal is not a Vector. When a transform stretches an object, the moves
// along its surface stretch with it. A normal that stretched in the same way
// would lean over, and no longer be at a right angle to the surface. So a
// transform carries a normal by a rule of its own
// (include/umbra/base/math/transform.h), and a normal is a type of its own. It
// always has length 1, so it is never zero. A sum of normals may have any
// length, so it is a vector.
//
// The cross product. Two vectors that point different ways are two sides of a
// parallelogram. Their cross product is a vector at a right angle to both,
// whose length is the area of the parallelogram. For example, the cross product
// of (1, 0, 0) and (0, 1, 0) is (0, 0, 1): along z, with length 1, the area of
// a square of side 1. In the other order it is (0, 0, −1). The normal of a
// triangle is the cross product of two of its sides, brought to length 1.
//
// Interpolation. Interpolation finds a value part of the way between two known
// ones. A number from 0 to 1, the fraction, says how far along the way:
//
//   start      result                       end
//     ●──────────◆───────────────────────────●
//     0          ¼             ½             1    fraction
//
// The result takes a share of each point: at ¼, ¾ of the start and ¼ of the
// end. From (1, 2, 3) to (5, 6, −1), that is (2, 3, 2). Its x is ¾·1 + ¼·5 = 2.
// This sum of points has a meaning, because the shares add up to 1. If the
// origin moves by 10 m, both ends move by 10 m, and so does the result.
//
// In the code. Every operation takes values of one space, and gives a value of
// that space. A value of another space does not compile, and neither does an
// operation without a meaning. Each value also has a scalar, the type of its
// numbers, float or double. The values hold the numbers of Imath's Vec3, and
// every operation forwards to Imath's own
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). Other
// modules read the numbers by name: x(), y() and z(). Only umbra::base::math
// reaches a value's Imath form, through imath_internal::Access. The values are
// single-source (include/umbra/base/core/single_source.h), and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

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

// The dot product of two vectors: the products of their numbers, axis by axis,
// added up. It equals their lengths times the cosine of the angle between them.
// include/umbra/base/math/direction.h explains it, and gives the cosine itself.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Dot(const Vector<Space, T>& left,
                                                const Vector<Space, T>& right)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(left).dot(imath_internal::ToImath(right));
}

// The dot product of a normal and a vector: how far the vector goes along the
// normal. It is positive when the vector points to the side that the normal
// faces, negative when it points to the other side, and 0 when it runs along
// the surface.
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

// The cross product of two vectors (see the file's description). It is at a
// right angle to both, and as long as the area of the parallelogram whose sides
// they are. Seen from its tip, the turn from `left` to `right`, the shorter
// way, is counterclockwise. The other order gives the opposite.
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

// The point `fraction` of the way from `start` to `end`, along the straight
// line between them (see Interpolation, in the file's description). Imath's
// lerp computes it: (1 − fraction) · start + fraction · end.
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
