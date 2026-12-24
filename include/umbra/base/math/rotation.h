// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Rotations, held as quaternions, and the blend between two rotations. This
// file owns what a rotation is, what a quaternion is, and what slerp is.
//
// Rotations. A rotation turns things about a line through the origin, its axis,
// by an angle. It changes no length and no shape. However many turns are made
// one after another, the result is always a single turn about some axis.
//
// The problem. A transform can hold a rotation as a matrix of nine numbers
// (include/umbra/base/math/transform.h). But an object that spins has to be
// placed at times in between two known rotations. Mixing the nine numbers of
// two matrices, half of each, does not give the rotation halfway. It gives a
// matrix that also shrinks the object. For a turn by 0° and one by 180°, the
// half and half mix flattens the object onto the axis.
//
// The solution. A rotation held as four numbers blends well. The four numbers
// are called a quaternion. They hold the axis and half the angle. For a turn by
// the angle θ about the axis a, a direction of length 1:
//
//   r         = cos(θ/2)
//   (i, j, k) = sin(θ/2) · a
//
// r is called the real part, and (i, j, k) the imaginary part.
//
// For example, a quarter turn about z has θ = 90°. So r = cos 45° ≈ 0.707, and
// (i, j, k) = (0, 0, sin 45°) ≈ (0, 0, 0.707). No turn at all is r = 1 and
// (0, 0, 0).
//
// Two facts about these four numbers matter below:
//
// - Their squares add up to 1, since cos² + sin² = 1. So the quaternion has
//   length 1, with length as Pythagoras gives it, in four numbers.
// - Turning all four signs around gives the same rotation. It adds 360° to the
//   angle θ, which ends in the same place. So q and −q are one rotation.
//
// The matrix. To turn a point, the quaternion becomes a transform. The formulas
// for its matrix are short because they count on the length of 1. A quaternion
// of another length would give a matrix that also stretches. So Rotation brings
// the four numbers to length 1 as it is made. This is allowed because q and any
// multiple of q name the same axis and angle.
//
// Slerp. Every quaternion of length 1 lies on a sphere of radius 1 around zero.
// It is a sphere in four dimensions, but two rotations and the center lie in
// one flat slice of it, which is a circle:
//
//             ···●···  halfway along the arc: still a rotation
//          ·     │     ·
//    q₀  ●───────○───────●  q₁
//         ╲      │      ╱
//          ╲     │     ╱       ○ halfway along the straight line:
//            ╲   │   ╱           too short, so no longer a rotation
//              ╲ │ ╱
//                ● center
//
// Mixing the numbers of q₀ and q₁ follows the straight line, and leaves the
// sphere. Slerp, short for spherical linear interpolation, follows the arc, at
// an even speed. Halfway between no turn and a quarter turn, it gives an eighth
// of a turn. With Ω the angle between q₀ and q₁ as seen from the center, the
// rotation at a fraction w of the way is
//
//   slerp(q₀, q₁; w) = (sin((1 − w) Ω) q₀ + sin(w Ω) q₁) / sin Ω
//   cos Ω = q₀ · q₁
//
// where q₀ · q₁ multiplies the numbers in pairs and adds the four products, as
// a dot product does (include/umbra/base/math/direction.h).
//
// The shorter way. q₁ and −q₁ are the same rotation, and lie on opposite sides
// of the sphere. So there are two arcs from q₀, one shorter than the other. The
// longer one would spin the object the long way round. When q₀ · q₁ is
// negative, −q₁ is the nearer of the two, and slerp goes there instead.
//
// include/umbra/render/frontend/delegate/motion.h blends the rotations of
// objects that move in this way.
//
// In the code. A Rotation is typed by the space it starts from and the space it
// gives, as a transform is. It holds the numbers of Imath's Quat, and forwards
// to Imath's operations (docs/adr/0067-the-rest-of-imath-carries-its-space.md).
// It is single-source (include/umbra/base/core/single_source.h), and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Ken Shoemake, "Animating Rotation with Quaternion Curves", Computer
//   Graphics 19(3) (Proceedings of SIGGRAPH 85), 1985,
//   doi:10.1145/325165.325242; slerp.

#pragma once

#include <Imath/ImathQuat.h>

#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::math {

// A rotation from the space `From` to the space `To`, about their common
// origin, as a unit quaternion of scalar T.
template <typename From, typename To, typename T>
class Rotation {
 public:
  // The identity's quaternion, r = 1 and (i, j, k) = 0: no turn at all.
  constexpr Rotation() = default;

  // The rotation of the quaternion of real part `real` and imaginary part
  // (`i_part`, `j_part`, `k_part`). Imath's normalized first divides the four
  // numbers by their length, since q and q/|q| are the same rotation. The zero
  // quaternion names no axis and no angle, and gives the identity.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation OfQuaternion(
      T real, T i_part, T j_part, T k_part) UMBRA_NONBLOCKING {
    return FromImath(Imath::Quat<T>(real, i_part, j_part, k_part).normalized());
  }

  // The rotation by `angle` about `axis`. It turns counterclockwise as seen
  // from the tip of the axis, looking back toward the origin. So a quarter turn
  // about +Z takes +X to +Y. Imath's setAxisAngle makes its quaternion, by the
  // formula of the file's description.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation AboutAxis(
      const Direction<From, T>& axis,
      quantity::Radians<T> angle) UMBRA_NONBLOCKING {
    Imath::Quat<T> quaternion;
    quaternion.setAxisAngle(imath_internal::ToImath(axis), angle.Value());
    return FromImath(quaternion);
  }

  // The rotation as a transform: its 4×4 matrix for row vectors, with no
  // translation, as Imath's toMatrix44 builds it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Transform<From, To, T> AsTransform()
      const UMBRA_NONBLOCKING {
    return imath_internal::FromImath<Transform<From, To, T>>(
        ToImath().toMatrix44());
  }

  // Whether the two are the same quaternion, number for number. q and −q
  // are the same rotation, yet not equal.
  friend constexpr bool operator==(const Rotation&, const Rotation&) = default;

 private:
  friend struct imath_internal::Access;

  // The rotation that `quaternion` is. `quaternion` has unit length.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation FromImath(
      const Imath::Quat<T>& quaternion) {
    Rotation rotation;
    rotation.real_ = quaternion.r;
    rotation.i_ = quaternion.v.x;
    rotation.j_ = quaternion.v.y;
    rotation.k_ = quaternion.v.z;
    return rotation;
  }
  // Its quaternion, as Imath holds it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Imath::Quat<T> ToImath() const {
    return {real_, i_, j_, k_};
  }

  // Its four numbers, laid out as Imath's Quat lays them out: the real part r,
  // then the imaginary part (i, j, k).
  T real_{1};
  // See real_.
  T i_{0};
  // See real_.
  T j_{0};
  // See real_.
  T k_{0};
};

// The rotations in single precision, which the kernels compute in, and in
// double precision, which the host computes in.
template <typename From, typename To>
using Rotationf = Rotation<From, To, float>;
// See Rotationf.
template <typename From, typename To>
using Rotationd = Rotation<From, To, double>;

// The rotation `fraction` of the way from `start` to `end`, the shorter way
// round, by Imath's slerpShortestArc (see Slerp, in the file's description).
// `fraction` runs from 0 at `start` to 1 at `end`.
template <typename From, typename To, typename T>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr Rotation<From, To, T> Slerp(
    const Rotation<From, To, T>& start, const Rotation<From, To, T>& end,
    std::type_identity_t<T> fraction) UMBRA_NONBLOCKING {
  return imath_internal::FromImath<Rotation<From, To, T>>(
      Imath::slerpShortestArc(imath_internal::ToImath(start),
                              imath_internal::ToImath(end), fraction));
}

static_assert(
    values_internal::kLaysOutAs<Rotationf<Object, World>, Imath::Quatf>);
static_assert(
    values_internal::kLaysOutAs<Rotationd<Object, World>, Imath::Quatd>);

}  // namespace umbra::base::math

UMBRA_ASSUME_NONNULL_END
