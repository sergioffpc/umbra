// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Directions, and the cosine that only directions and normals give. A
// direction is a vector of unit length (include/umbra/base/math/values.h). It
// is typed by its coordinate space and scalar, as the other values are. This
// file owns three things: what a direction is, why a cosine needs one, and
// how near to 1 the length of a unit vector is.
//
// Every operation forwards to Imath's
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md). The
// file is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Directions. A direction says which way something lies, such as where a
// camera ray goes, or the way to a light. Two constructions make one:
//
// - Normalizing a vector. The normalization also returns the length the
//   vector had.
// - FromUnit, the checked construction, for a vector known to have unit
//   length.
//
// A transform that scales changes a vector's length. So a transformed
// direction is a vector (see include/umbra/base/math/transform.h). Code that
// needs a direction normalizes that vector again. The length that this
// normalization returns is the factor by which distances along a ray grow
// from one space to the other. A ray that a device traces counts its
// parameter in lengths of its direction. Such a ray keeps a vector
// (include/umbra/base/math/ray.h).
//
// Cosines. A direction and a normal are the two values of unit length.
// Length matters most for a cosine. The dot product of two vectors is the
// product of their lengths and the cosine of the angle θ between them:
//
//   a·b = |a| |b| cos θ
//
// So a·b is cos θ only when both vectors have unit length. For example, if
// a has length 2, a·b is 2 cos θ. A shading formula built on that wrong
// cosine gives a wrong image that looks plausible. So the cosine is a
// function of its own, Cosine, which takes only directions and normals.
// Dot takes vectors of any length, and returns the dot product.
//
// Unit length. The type does not say everything. The zero vector
// normalizes to zero. A vector that holds an infinity or a NaN normalizes
// to NaN. So a function that returns a direction or a normal it computed
// states a contract: the result has unit length, as IsUnitLength checks
// (see CONTRIBUTING.md, "Contracts").
//
// Turning +Z to an axis. A sampling routine often draws a direction about
// +Z, then turns +Z to a normal or to the axis of a cone. AboutAxis does
// that turn with the two axes across of Duff et al. They need no square
// root, and hold for any axis.
//
// Sources:
// - Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler,
//   Max Liani and Ryusuke Villemin, "Building an Orthonormal Basis,
//   Revisited", Journal of Computer Graphics Techniques 6(1), 2017: the two
//   directions across an axis.

#pragma once

#include <Imath/ImathMath.h>
#include <Imath/ImathVec.h>

#include <cmath>
#include <limits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// How far from 1 the squared length of a unit vector may be. Take a vector
// normalized in T, then carried by a rotation or narrowed from double. It
// has unit length only to within its roundings. Each rounding is up to half
// an epsilon of T. The normalization adds a few, and a 3×3 product a dozen.
// Squaring the length doubles them. 64 epsilons cover them with room. In
// float, 64 epsilons are still under 10⁻⁵, far below any mistaken length.
template <typename T>
inline constexpr T kUnitLengthTolerance =
    T{64} * std::numeric_limits<T>::epsilon();

// Whether `vector` has unit length, within kUnitLengthTolerance. A vector
// that holds an infinity or a NaN does not.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsUnitLength(
    const Vector<Space, T>& vector) UMBRA_NONBLOCKING {
  return Imath::equalWithAbsError(imath_internal::ToImath(vector).length2(),
                                  T{1}, kUnitLengthTolerance<T>);
}

// A vector normalized, which makes the directions of unit length. It is
// declared here so that Direction can name it as a friend. Its definition
// follows Direction's.
template <typename Space, typename T>
struct Normalization;

// A direction of `Space`, a vector of unit length, of scalar T.
template <typename Space, typename T>
class Direction {
 public:
  // `unit`, a vector that its caller knows to have unit length: the checked
  // construction. UMBRA_EXPECTS checks the length in a debug build only. So
  // the check costs the hot path nothing in Release
  // (docs/adr/0059-invariants-no-type-expresses-are-asserted.md). A vector
  // of any length goes through Normalized instead.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Direction FromUnit(
      const Vector<Space, T>& unit) UMBRA_NONBLOCKING {
    UMBRA_EXPECTS(IsUnitLength(unit),
                  "a direction is made from a vector of unit length");
    return Direction(imath_internal::ToImath(unit));
  }
  // The direction `other`, in the precision of T. The conversion is
  // explicit, and keeps the space.
  template <typename U>
  UMBRA_HOST_DEVICE constexpr explicit Direction(
      const Direction<Space, U>& other)
      : Direction(Imath::Vec3<T>(imath_internal::ToImath(other))) {}

  // The same unit vector, as a vector. The conversion is explicit, since a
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
  // The opposite of `direction`, which points back the way it came. It has
  // unit length as `direction` has, so nothing checks it again.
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

  // The direction's three numbers, laid out as Point's are (see
  // Point::x_).
  T x_{0};
  // See x_.
  T y_{0};
  // See x_.
  T z_{0};
};

// A vector normalized: its direction, and the length it had. A caller
// needs the length as often as the direction. The length is the factor by
// which distances along a ray grow from one space to another.
template <typename Space, typename T>
struct Normalization {
  // `vector` normalized: divided by its length, as Imath's normalized
  // divides it. Unlike normalized, it keeps the length it divided by. A
  // second length() would take the square root again.
  //
  // When `vector` is zero, the direction is zero and the length is 0. This
  // is the one exception to the rule that a value of unit length always has
  // unit length. The exception is safe because the result carries the
  // evidence beside it: its length of 0. A caller that may meet the zero
  // vector checks that length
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
// See Directionf.
template <typename Space>
using Directiond = Direction<Space, double>;

// The vector `distance` long along `direction`. It goes from the origin of a
// ray of that direction to the ray's point at that distance. A negative
// distance points behind the origin.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    quantity::Meters<T> distance,
    const Direction<Space, T>& direction) UMBRA_NONBLOCKING {
  return distance.Value() * direction.AsVector();
}

// See the distance times a direction.
template <typename Space, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Vector<Space, T> operator*(
    const Direction<Space, T>& direction,
    quantity::Meters<T> distance) UMBRA_NONBLOCKING {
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
// normal. A cosine is taken between these values only.
template <template <typename, typename> class Kind>
inline constexpr bool kOfUnitLength = false;
// See the primary template.
template <>
inline constexpr bool kOfUnitLength<Direction> = true;
// See the primary template.
template <>
inline constexpr bool kOfUnitLength<Normal> = true;

}  // namespace values_internal

// Whether `value`, a direction or a normal, has unit length, as its type
// says. It is false for the zero that normalizing the zero vector gives. It
// is false for the NaN of a vector that is not finite, too.
template <template <typename, typename> class Kind, typename Space, typename T>
  requires(values_internal::kOfUnitLength<Kind>)
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsUnitLength(
    const Kind<Space, T>& value) UMBRA_NONBLOCKING {
  return IsUnitLength(value.AsVector());
}

// The cosine of the angle between `left` and `right`. Both are values of
// unit length of one space, directions or normals. The cosine is their dot
// product, by Imath's, which is the cosine only because both have unit
// length. A vector does not compile here. Code normalizes a vector of any
// length first.
template <template <typename, typename> class Left,
          template <typename, typename> class Right, typename Space, typename T>
  requires(values_internal::kOfUnitLength<Left> &&
           values_internal::kOfUnitLength<Right>)
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Cosine(const Left<Space, T>& left,
                                                   const Right<Space, T>& right)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(left).dot(imath_internal::ToImath(right));
}

// The direction of `local` once +Z turns to `axis`. `axis` and `local` are
// vectors of unit length, and `local` is given about +Z. The file's
// description says how the turn is built.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] inline Directionf<Space> AboutAxis(
    const Vectorf<Space>& axis, const Vectorf<Space>& local) UMBRA_NONBLOCKING {
  const float sign = std::copysign(1.0F, axis.z());
  const float inverse = -1.0F / (sign + axis.z());
  const float shared = axis.x() * axis.y() * inverse;
  const Vectorf<Space> across(1.0F + (sign * axis.x() * axis.x() * inverse),
                              sign * shared, -sign * axis.x());
  const Vectorf<Space> along(shared, sign + (axis.y() * axis.y() * inverse),
                             -axis.y());
  // The sum is normalized again, since rounding leaves it a few ulps off
  // unit length.
  return Normalized((local.x() * across) + (local.y() * along) +
                    (local.z() * axis))
      .direction;
}

static_assert(values_internal::kLaysOutAs<Directionf<World>, Imath::V3f>);
static_assert(values_internal::kLaysOutAs<Directiond<World>, Imath::V3d>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
