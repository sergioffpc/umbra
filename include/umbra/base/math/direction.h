// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Directions, and the angle between two of them. This file owns what a
// direction is, what the dot product and the cosine are, how near to 1 the
// length of a unit vector has to be, and how to turn +Z to any axis.
//
// Directions. A direction says which way something lies, and not how far, such
// as the way a camera's ray goes or the way to a light. It is a vector
// (include/umbra/base/math/values.h) whose length is 1. Such a length is called
// unit length.
//
// Normalizing. Any vector but zero gives a direction. Divide its three numbers
// by its length, and it points the same way with a length of 1. This is called
// normalizing. For example, (0, 3, 4) has length √(3² + 4²) = 5, and normalizes
// to (0, 0.6, 0.8). There are two ways to make a Direction:
//
// - Normalized divides a vector by its length. It gives the length back beside
//   the direction, since callers often need both.
// - FromUnit takes a vector that the caller knows to have unit length. Debug
//   builds check it.
//
// A transform may stretch what it carries, so the image of a direction may have
// any length. It is a Vector, not a Direction
// (include/umbra/base/math/transform.h). Normalizing the image gives a
// direction again. The length that the image had says how much longer distances
// along the ray became. A ray that a device traces keeps the vector as it is,
// since its parameter counts lengths of that vector
// (include/umbra/base/math/ray.h).
//
// The cosine. The renderer often asks how closely two directions agree. A lamp
// straight above a table lights it fully, and a lamp low at its side hardly at
// all. The answer is the cosine of the angle between the two:
//
//   angle      0°       60°       90°            180°
//   cosine     1        ½         0              −1
//              alike              right angle    opposite
//
// The dot product. Finding the cosine needs no angle. Multiply the two x's, the
// two y's and the two z's, and add the three products. That sum is the dot
// product a·b. To see why it is the cosine, let b lie along the x axis, so that
// b = (1, 0, 0). The sum is then the x of a, which is how far a reaches along
// b:
//
//               ╱│
//      a      ╱  │
//    (length ╱   │
//      1)  ╱     │
//        ╱ θ     │
//      ●─────────┴────────▶ b
//      ├─────────┤
//       the x of a
//
// The cosine of the angle θ is the side next to it divided by the longest side
// of the triangle. That is the x of a divided by 1, the length of a. Turning a
// and b together changes neither the angle nor the sum, so the same holds
// whichever way b points.
//
// The mistake this invites. The dot product is the cosine only because both
// lengths are 1. For vectors of any length, it is
//
//   a·b = |a| |b| cos θ
//
// where |a| is the length of a. If a has length 2, a·b is twice the cosine. A
// surface would then look twice as bright as it should, and the image would
// still look plausible. So the cosine is a function of its own, Cosine, which
// takes only directions and normals, the two types whose length is 1. Dot takes
// vectors of any length, and gives the dot product.
//
// What the type cannot promise. The zero vector points nowhere, and normalizes
// to zero. A vector that holds an infinity or a NaN normalizes to NaN. So a
// function that returns a direction or a normal it computed states a contract
// (include/umbra/base/core/safety.h): the result has unit length, as
// IsUnitLength checks (see CONTRIBUTING.md, "Contracts").
//
// Turning +Z to an axis. Some code draws directions at random around a surface
// normal, or around the axis of a cone of light. The formulas for that are easy
// when the axis is +Z. So the code draws a direction about +Z, and AboutAxis
// then turns +Z to the axis that is wanted, and the drawn direction with it:
//
//      +Z
//       ▲    ▲ local                       ●──────────────▶ axis
//       │   ╱               turn             ╲
//       │  ╱               ─────▶              ╲
//       │ ╱                                      ╲
//       ●                                          ▶ result
//
// The numbers of the drawn direction say how far it goes along +X, +Y and +Z.
// AboutAxis goes equally far along three other directions instead:
//
// 1. It finds two directions, across and along, that are at right angles to the
//    axis and to each other. Many such pairs exist, and any of them does.
// 2. It adds up local.x times across, local.y times along, and local.z times
//    the axis.
//
// The pair comes from a formula of Duff et al. It needs no square root, and
// holds for every axis. For an axis (x, y, z), let s be 1 when z is 0 or more,
// and −1 when z is less than 0:
//
//   f      = −1 / (s + z)
//   across = (1 + s·x²·f,  s·x·y·f,  −s·x)
//   along  = (x·y·f,  s + y²·f,  −y)
//
// Since s has the sign of z, or is 1 when z is 0, s + z is at least 1 in size,
// never near 0. So the division is safe.
//
// A float has two zeros, +0 and −0, which compare equal. Duff et al. take s
// from the sign bit of z, so a −0 gives s = −1, and a different pair from the
// one that +0 gives. The two pairs differ by a turn about the axis, whose angle
// depends on x and y: half a turn for the axis (−1, 0, ±0). Both pairs are
// right. But a CPU and a GPU that compute the same normal in a different order
// of operations may end with different zeros. The same random numbers would
// then send a bounce off a face whose normal has z = 0 and x other than 0, such
// as a wall that faces along x, in two different directions on the two devices.
// So both zeros give s = 1 here.
//
// The file is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md). A
// direction is typed by its coordinate space and its scalar, as the other
// values are, and its operations forward to Imath's
// (docs/adr/0063-points-vectors-and-transforms-carry-their-space.md).
//
// Sources:
// - Tom Duff, James Burgess, Per Christensen, Christophe Hery, Andrew Kensler,
//   Max Liani and Ryusuke Villemin, "Building an Orthonormal Basis, Revisited",
//   Journal of Computer Graphics Techniques 6(1), 2017: the two directions
//   across an axis.

#pragma once

#include <Imath/ImathMath.h>
#include <Imath/ImathVec.h>

#include <limits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// How far from 1 the squared length of a unit vector may be. Arithmetic rounds,
// so a vector that was normalized has a length very near 1, and seldom 1
// itself. The tolerance has to let these errors through, and no real mistake.
// An epsilon is the gap between 1 and the next number of type T, and one
// rounding is wrong by up to half of it. Normalizing makes a few such errors,
// and a rotation of the vector afterwards about a dozen. Squaring the length
// doubles them. 64 epsilons cover them all with room. In float they are still
// under 10⁻⁵, far below any mistaken length.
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

// The cosine of the angle between `left` and `right`, two directions or normals
// of one space: 1 when they point the same way, 0 at a right angle, −1 when
// they are opposite. It is their dot product, by Imath's, which is the cosine
// because both have unit length. A vector does not compile here. Code
// normalizes a vector of any length first.
template <template <typename, typename> class Left,
          template <typename, typename> class Right, typename Space, typename T>
  requires(values_internal::kOfUnitLength<Left> &&
           values_internal::kOfUnitLength<Right>)
UMBRA_HOST_DEVICE [[nodiscard]] constexpr T Cosine(const Left<Space, T>& left,
                                                   const Right<Space, T>& right)
    UMBRA_NONBLOCKING {
  return imath_internal::ToImath(left).dot(imath_internal::ToImath(right));
}

// The direction that `local` has once +Z is turned to `axis`. Both are vectors
// of unit length. For example, a `local` of (0, 0, 1) gives `axis` itself. The
// file's description says how the turn is built.
template <typename Space>
UMBRA_HOST_DEVICE [[nodiscard]] inline Directionf<Space> AboutAxis(
    const Vectorf<Space>& axis, const Vectorf<Space>& local) UMBRA_NONBLOCKING {
  // −0 counts as +0, as the file's description says.
  const float sign = axis.z() >= 0.0F ? 1.0F : -1.0F;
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
