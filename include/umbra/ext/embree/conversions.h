// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions between Embree's types and umbra's. They cover matrices, the
// range of t a ray is traced over, and the bounds and rays of a user
// geometry's callbacks. They also cover the hits those callbacks report.
//
// The ray parameter t says where along a ray something lies. Embree holds it
// as a float, in tnear and tfar. Both count lengths of the ray's direction,
// whatever that length is. The functions here take and give umbra's type for
// t, a math::RayParameter (include/umbra/math/ray.h). No caller thus reads or
// writes the raw number. The functions that every ray calls are inline.
//
// A user geometry is how the CPU device's shaped lights enter Embree's BVHs.
// Embree asks the user geometry for its primitive's bounds. Embree then calls
// it with packets of rays, in light space, the light's own frame. The user
// geometry intersects them with the analytic shapes of
// include/umbra/light/light_shapes.h. See src/device/cpu/trace.h for how a
// ray is traced. Every function here converts a layout, and none computes.

#pragma once

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_ray.h>

#include <array>
#include <limits>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/box.h"
#include "umbra/math/ray.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::embree {

// `transform`'s matrix as the 16 floats of Embree's column-major matrix. The
// floats are the same numbers in the same order, row by row. umbra's matrix M
// acts on row vectors, as p·M. Embree's acts on column vectors, and its
// matrix is the transpose Mᵀ, as Mᵀ·p. Mᵀ stored by columns is M stored by
// rows. The numbers narrow to float, Embree's precision. See
// include/umbra/math/transform.h.
template <typename From, typename To>
[[nodiscard]] std::array<float, 16> EmbreeMatrix(
    const math::Transformd<From, To>& transform) {
  return math::RowMajor<float>(transform);
}

// `bounds`, the box around a light's shape in light space, as Embree's
// bounds. The min and max corners stay in light space. Embree's padding
// fields are 0.
[[nodiscard]] RTCBounds EmbreeBounds(const math::Boxf<math::Light>& bounds);

// The box that Embree's `bounds` of a scene of instances hold, in the world.
// Embree gives an empty scene a box whose min corner lies above its max.
[[nodiscard]] math::Boxf<math::World> WorldBox(const RTCBounds& bounds);

// Sets the range `ray` is traced over: tnear to `t_min` and tfar to `t_max`.
// Both ends are included.
inline void SetRange(RTCRay& ray, math::RayParameter<float> t_min,
                     math::RayParameter<float> t_max) [[clang::nonblocking]] {
  ray.tnear = t_min.Value();
  ray.tfar = t_max.Value();
}

// Where along `ray` its nearest hit so far lies: the ray's tfar. Embree
// shortens tfar to each hit it finds. The value is the same in the space of
// every instance.
[[nodiscard]] inline math::RayParameter<float> HitParameterOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return math::RayParameter<float>(ray.tfar);
}

// Records `parameter` as the nearest hit so far of the ray in `lane`. The
// packet `rays` holds `count` rays. A user geometry's callback shortens the
// ray's tfar this way.
inline void SetHitParameter(RTCRayN* rays, unsigned int count,
                            unsigned int lane,
                            math::RayParameter<float> parameter)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = parameter.Value();
}

// Records that something blocks the shadow ray in `lane`. The packet `rays`
// holds `count` rays. Embree reads a tfar of −∞ as occluded.
inline void SetOccluded(RTCRayN* rays, unsigned int count, unsigned int lane)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = -std::numeric_limits<float>::infinity();
}

// Whether something blocks `ray`, a shadow ray that rtcOccluded1 traced.
// Embree sets the tfar of a blocked ray to −∞.
[[nodiscard]] inline bool IsOccluded(const RTCRay& ray) [[clang::nonblocking]] {
  return ray.tfar == -std::numeric_limits<float>::infinity();
}

// The lanes of a packet of `count` rays, from the mask `valid` that Embree
// passes a user geometry's callbacks. A lane is nonzero where its ray is
// valid.
[[nodiscard]] std::span<const int> Lanes(const int* valid UMBRA_LIFETIMEBOUND,
                                         unsigned int count)
    [[clang::nonblocking]];

// The ray Embree passes a user geometry's callbacks, in the geometry's own
// space. Embree has carried the ray through the instance's inverse
// transform. Its direction may thus not be of unit length. Its
// [tnear, tfar] is the range of t still open, and tfar is the nearest hit so
// far.
[[nodiscard]] inline light::ShapeRay ShapeRayOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return {
      .origin = {ray.org_x, ray.org_y, ray.org_z},
      .direction = {ray.dir_x, ray.dir_y, ray.dir_z},
      .t_min = math::RayParameter<float>(ray.tnear),
      .t_max = math::RayParameter<float>(ray.tfar),
  };
}

// The hit `shape_hit` on the user primitive that `args` intersects, for
// Embree to record. It holds the shape's normal, in light space, as the
// geometric normal. It holds the primitive, geometry and instance ids of
// `args`. The hit's t goes to the ray's tfar, which SetHitParameter sets.
[[nodiscard]] RTCHit HitOf(const light::ShapeHit& shape_hit,
                           const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]];

}  // namespace umbra::ext::embree

UMBRA_ASSUME_NONNULL_END
