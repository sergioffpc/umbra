// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Directions: the vectors of unit length (include/umbra/math/values.h),
// typed as the other values are by their coordinate space and scalar, and
// the cosine, which only they and normals give. Every operation forwards
// to Imath's
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md);
// single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what
// a direction is, why a cosine needs one, and how near to 1 a length is
// that of a unit vector.
//
// A direction is a vector of unit length: where a camera ray goes, the way
// to a light. It is made only by normalizing a vector, which gives the
// length the vector had as well, or by the checked construction FromUnit,
// for a vector known to be of unit length. A transform that scales changes
// its length, so a transformed direction is a vector (see
// include/umbra/math/transform.h), which is normalized again where a
// direction is needed; the length that normalization gives is the factor
// by which distances along a ray grow from one space to the other. A ray
// whose parameter counts lengths of its direction, as a ray a device traces
// is, keeps a vector (include/umbra/math/ray.h).
//
// A direction and a normal are the two values of unit length, and length
// matters most for a cosine. The dot product of two vectors is the product
// of their lengths and the cosine of the angle θ between them,
// a·b = |a| |b| cos θ, so it is cos θ only when both are of unit length:
// with a vector of any length, a cosine taken as a dot product is off by
// that length, and a shading formula built on it is wrong without looking
// so. So the cosine is a function of its own, Cosine, which takes
// directions and normals only; Dot, which takes vectors, gives the dot
// product, of whatever length.
//
// The type does not say everything. The zero vector normalized is zero, and
// a vector that holds an infinity or a NaN normalizes to NaN, so a function
// that returns a direction or a normal it computed states, as its contract,
// that it is of unit length: IsUnitLength (see CONTRIBUTING.md, "Contracts").

#pragma once

#include <Imath/ImathMath.h>
#include <Imath/ImathVec.h>

#include <limits>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// How far from 1 the squared length of a unit vector may be: a vector
// normalized in T, then carried by a rotation or narrowed from double, is of
// unit length only to within its roundings, each of up to half an epsilon of
// T, a few for the normalization and a dozen for a 3×3 product, doubled in
// the square. 64 epsilons cover them with room, and are still under 10⁻⁵ in
// float, far below any mistaken length.
template <typename T>
inline constexpr T kUnitLengthTolerance =
    T{64} * std::numeric_limits<T>::epsilon();

// Whether `vector` is of unit length, within kUnitLengthTolerance; one that
// holds an infinity or a NaN is not.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsUnitLength(
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return Imath::equalWithAbsError(imath_internal::ToImath(vector).length2(),
                                  T{1}, kUnitLengthTolerance<T>);
}

// A vector normalized, which makes the directions of unit length: declared
// here for Direction to name it as a friend, defined after it.
template <typename Space, typename T>
struct Normalization;

// A direction of `Space`, a vector of unit length, of scalar T.
template <typename Space, typename T>
class Direction {
 public:
  // `unit`, a vector its caller knows to be of unit length: the checked
  // construction. Its length is checked by UMBRA_EXPECTS, in a debug build
  // only, so that it costs the hot path nothing in Release
  // (docs/adr/0059-invariants-no-type-expresses-are-asserted.md); a vector
  // of any length is normalized instead (see Normalized).
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Direction FromUnit(
      const Vector<Space, T>& unit) UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(IsUnitLength(unit),
                  "a direction is made from a vector of unit length");
    return Direction(imath_internal::ToImath(unit));
  }
  // The direction `other` is, in the precision of T: an explicit
  // conversion, which keeps the space.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Direction(
      const Direction<Space, U>& other)
      : Direction(Imath::Vec3<T>(imath_internal::ToImath(other))) {}

  // The same unit vector, as a vector: an explicit conversion, since a
  // vector of any length is not a direction.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> AsVector() const {
    return {x_, y_, z_};
  }

  // Its components, one by one.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T x() const { return x_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T y() const { return y_; }
  // See x().
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr T z() const { return z_; }

  // Whether the two are the same direction, component for component.
  friend constexpr bool operator==(const Direction&,
                                   const Direction&) = default;
  // The opposite of `direction`, which points back the way it came: of
  // unit length as `direction` is, so not checked again.
  UMBRA_HOST_DEVICE [[nodiscard]] friend constexpr Direction operator-(
      const Direction& direction) UMBRA_NONBLOCKING {
    return Direction(-imath_internal::ToImath(direction));
  }

 private:
  friend struct imath_internal::Access;

  // Its components, as Imath holds them.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Vec3<T> ToImath() const {
    return {x_, y_, z_};
  }

  // Holds `unit`, of unit length.
  UMBRA_HOST_DEVICE constexpr explicit Direction(const Imath::Vec3<T>& unit)
      : x_(unit.x), y_(unit.y), z_(unit.z) {}

  // A normalization makes a direction from the vector it divides.
  friend struct Normalization<Space, T>;

  // Its three numbers: see Point's.
  T x_{0};
  // See x_.
  T y_{0};
  // See x_.
  T z_{0};
};

// A vector normalized: its direction, and the length it had, which a
// caller needs as often as the direction, as the factor by which distances
// along a ray grow from one space to another.
template <typename Space, typename T>
struct Normalization {
  // `vector` normalized: divided by its length, as Imath's normalized
  // divides it, but with the length it divided by kept, where normalized
  // discards it and a second length() would take its square root again.
  // Zero, and of length 0, when `vector` is: the one exception to the rule
  // that a value of unit length is of unit length always, allowed because
  // the result carries the evidence beside it, its length of 0, which a
  // caller that may meet the zero vector tells it by
  // (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
  UMBRA_HOST_DEVICE constexpr explicit Normalization(
      const Vector<Space, T>& vector) UMBRA_NONBLOCKING
      : Normalization(imath_internal::ToImath(vector),
                      imath_internal::ToImath(vector).length()) {}

  // The vector divided by its length.
  Direction<Space, T> direction;
  // The vector's length, which the direction no longer holds.
  T length;

 private:
  // `value`, of length `value_length`, normalized.
  UMBRA_HOST_DEVICE constexpr Normalization(const Imath::Vec3<T>& value,
                                            T value_length) UMBRA_NONBLOCKING
      : direction(value_length == T{0} ? value : value / value_length),
        length(value_length) {}
};

// The directions in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename Space>
using Directionf = Direction<Space, float>;
// See Pointf.
template <typename Space>
using Directiond = Direction<Space, double>;

// The vector `distance` long along `direction`: from the origin of a ray of
// that direction to its point at that distance, behind it when negative.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    core::Meters<T> distance,
    const Direction<Space, T>& direction) UMBRA_NONBLOCKING {
  return distance.Value() * direction.AsVector();
}

// See the distance times a direction.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    const Direction<Space, T>& direction,
    core::Meters<T> distance) UMBRA_NONBLOCKING {
  return distance * direction;
}

// `vector` normalized: its direction and its length (see Normalization).
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Normalization<Space, T> Normalized(
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return Normalization<Space, T>(vector);
}

namespace values_internal {

// Whether `Kind` is a kind of value of unit length: a direction or a
// normal, the values a cosine is taken between.
template <template <typename, typename> class Kind>
inline constexpr bool kOfUnitLength = false;
// See the primary template.
template <>
inline constexpr bool kOfUnitLength<Direction> = true;
// See the primary template.
template <>
inline constexpr bool kOfUnitLength<Normal> = true;

}  // namespace values_internal

// Whether `value`, a direction or a normal, is of unit length, as its type
// says: false for the zero that normalizing the zero vector gives, and for
// the NaN of a vector that is not finite.
template <template <typename, typename> class Kind, typename Space, typename T>
  requires(values_internal::kOfUnitLength<Kind>)
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsUnitLength(
    const Kind<Space, T>& value) UMBRA_NONBLOCKING {
  return IsUnitLength(value.AsVector());
}

// The cosine of the angle between `left` and `right`, two values of unit
// length of one space, directions or normals: their dot product, by
// Imath's, which is the cosine only because both are of unit length. A
// vector does not compile here; one of any length is normalized first.
template <template <typename, typename> class Left,
          template <typename, typename> class Right, typename Space, typename T>
  requires(values_internal::kOfUnitLength<Left> &&
           values_internal::kOfUnitLength<Right>)
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Cosine(const Left<Space, T>& left,
                                                   const Right<Space, T>& right)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(left).dot(imath_internal::ToImath(right));
}

static_assert(values_internal::kLaysOutAs<Directionf<World>, Imath::V3f>);
static_assert(values_internal::kLaysOutAs<Directiond<World>, Imath::V3d>);

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
