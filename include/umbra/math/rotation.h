// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Rotations as unit quaternions, typed as transforms are by the space they
// start from and the space they give (include/umbra/math/transform.h). It
// holds Imath's Quat and forwards to Imath's operations
// (docs/adr/0067-the-rest-of-imath-carries-its-space.md); single-source,
// and never allocating (docs/adr/0003-no-allocations-on-the-hot-path.md).
// This file owns what a quaternion is.
//
// A quaternion q = r + v is a real part r and an imaginary vector
// v = (i, j, k). One of unit length, |q|² = r² + |v|² = 1, is the rotation
// by the angle θ about the unit axis a with r = cos(θ/2) and
// v = sin(θ/2)·a; it rotates a vector u as q u q⁻¹, so that q and −q are
// the same rotation, and so are q and q/|q|. Its matrix, for row vectors,
// is the 3×3 whose diagonal holds terms such as 1 − 2(j² + k²): it drops r²
// from them by taking |q| = 1, so a quaternion of another length gives a
// matrix that scales and shears as well as turns. A Rotation is of unit
// length by construction, normalized as it is made.
//
// Rotations are interpolated by spherical linear interpolation (slerp)
// rather than number by number, which would leave the unit sphere: at a
// weight w ∈ [0, 1] from q₀,
//
//   slerp(q₀, q₁; w) = (sin((1 − w) Ω) q₀ + sin(w Ω) q₁) / sin Ω,
//   cos Ω = q₀ · q₁,
//
// which turns at a constant angular rate along the great arc between them.
// q and −q are the same rotation, so q₁ is negated first when q₀ · q₁ < 0,
// for the shorter of the two arcs. src/delegate/motion.h blends transforms
// so.
//
// Sources:
// - Ken Shoemake, "Animating Rotation with Quaternion Curves", Computer
//   Graphics 19(3) (Proceedings of SIGGRAPH 85), 1985,
//   doi:10.1145/325165.325242; slerp.

#pragma once

#include <Imath/ImathQuat.h>

#include <type_traits>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::math {

// A rotation from the space `From` to the space `To`, about their common
// origin, as a unit quaternion of scalar T.
template <typename From, typename To, typename T>
class Rotation {
 public:
  // The identity's quaternion, 1 + 0: no turn at all.
  constexpr Rotation() = default;

  // The rotation of the quaternion `real` + (`i_part`, `j_part`, `k_part`),
  // its real part and the three numbers of its imaginary vector, normalized
  // first as Imath's normalized does it: q and q/|q| are the same
  // rotation. The zero quaternion, no rotation at all, gives the identity.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation OfQuaternion(
      T real, T i_part, T j_part, T k_part) UMBRA_NONBLOCKING {
    return FromImath(Imath::Quat<T>(real, i_part, j_part, k_part).normalized());
  }

  // The rotation by `angle` about `axis`, counterclockwise looking down the
  // axis toward the origin: cos(θ/2) + sin(θ/2) a, as Imath's setAxisAngle
  // makes it.
  UMBRA_HOST_DEVICE [[nodiscard]] static constexpr Rotation AboutAxis(
      const Direction<From, T>& axis,
      core::Radians<T> angle) UMBRA_NONBLOCKING {
    Imath::Quat<T> quaternion;
    quaternion.setAxisAngle(imath_internal::ToImath(axis), angle.Value());
    return FromImath(quaternion);
  }

  // Its transform: the 4×4 matrix of the rotation, for row vectors, with
  // no translation, as Imath's toMatrix44 builds it.
  UMBRA_HOST_DEVICE [[nodiscard]] constexpr Transform<From, To, T> AsTransform()
      const UMBRA_NONBLOCKING {
    return imath_internal::FromImath<Transform<From, To, T>>(
        ToImath().toMatrix44());
  }

  // Whether the two are the same quaternion, number for number: q and −q
  // are the same rotation, yet not equal.
  friend constexpr bool operator==(const Rotation&, const Rotation&) = default;

 private:
  friend struct imath_internal::Access;

  // The rotation `quaternion` is, of unit length.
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

  // Its four numbers, as Imath's Quat lays them out: the real part, then
  // the imaginary vector.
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

// The rotation `fraction` of the way from `start` to `end`, from 0 at
// `start` to 1 at `end`, along the shorter great arc between them, by
// Imath's slerpShortestArc.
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

}  // namespace umbra::math

UMBRA_ASSUME_NONNULL_END
