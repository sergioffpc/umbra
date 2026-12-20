// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Rotations as unit quaternions. A Rotation is typed by the space it starts
// from and the space it gives, as a transform is
// (include/umbra/base/math/transform.h). It holds the numbers of Imath's Quat,
// and forwards to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md). It is
// single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what a
// quaternion is.
//
// Quaternions. A quaternion q = r + v has a real part r and an imaginary
// vector v = (i, j, k). A quaternion of unit length is a rotation:
//
//   |q|² = r² + |v|² = 1
//   r = cos(θ/2),  v = sin(θ/2)·a
//
// θ is the angle of the rotation, and a its unit axis. For example, a turn
// of π/2 about z is r = cos(π/4) ≈ 0.707, v = (0, 0, 0.707). q rotates a
// vector u as q u q⁻¹. So q and −q are the same rotation, and so are q and
// q/|q|.
//
// The matrix. The matrix of q, for row vectors, is a 3×3. Its diagonal
// holds terms such as 1 − 2(j² + k²). Those terms drop r² by taking
// |q| = 1. So a quaternion of another length gives a matrix that scales and
// shears as well as turns. A Rotation has unit length by construction,
// since it is normalized as it is made.
//
// Interpolation. Interpolating a quaternion number by number would leave
// the unit sphere. So rotations are interpolated by spherical linear
// interpolation (slerp). At a weight w ∈ [0, 1] from q₀:
//
//   slerp(q₀, q₁; w) = (sin((1 − w) Ω) q₀ + sin(w Ω) q₁) / sin Ω
//   cos Ω = q₀ · q₁
//
// Slerp turns at a constant angular rate along the great arc between the
// two. q and −q are the same rotation. So slerp negates q₁ first when
// q₀ · q₁ < 0, to take the shorter of the two arcs.
// include/umbra/render/frontend/delegate/motion.h blends transforms this way.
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
  // The identity's quaternion, 1 + 0: no turn at all.
  constexpr Rotation() = default;

  // The rotation of the quaternion `real` + (`i_part`, `j_part`, `k_part`):
  // its real part and the three numbers of its imaginary vector. Imath's
  // normalized normalizes the quaternion first, since q and q/|q| are the
  // same rotation. The zero quaternion is no rotation at all, and gives the
  // identity.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation OfQuaternion(
      T real, T i_part, T j_part, T k_part) UMBRA_NONBLOCKING {
    return FromImath(Imath::Quat<T>(real, i_part, j_part, k_part).normalized());
  }

  // The rotation by `angle` about `axis`, counterclockwise looking down the
  // axis toward the origin. Imath's setAxisAngle makes it as
  // cos(θ/2) + sin(θ/2) a.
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

  // Its four numbers, laid out as Imath's Quat lays them out: the real
  // part, then the imaginary vector.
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

// The rotation `fraction` of the way from `start` to `end`, along the
// shorter great arc between them, by Imath's slerpShortestArc. `fraction`
// runs from 0 at `start` to 1 at `end`.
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
