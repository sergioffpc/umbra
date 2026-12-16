// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions between Embree's types and umbra's: matrices, the range of t a
// ray is traced over, the bounds and rays of a user geometry's callbacks, and
// the hits they report.
//
// Embree holds t, where along a ray something lies, as a float: tnear and
// tfar, which count lengths of the ray's direction, whatever its length. The
// functions that cross it take and give umbra's type of it, a
// math::RayParameter (include/umbra/math/ray.h), so that no caller reads or
// writes the raw number; the ones every ray calls are inline.
//
// A user geometry is how the CPU device's lights with a shape enter
// Embree's BVHs: Embree asks it for its primitive's bounds, and calls it
// with packets of rays, in the light's own space, to intersect them with
// the analytic shapes of include/umbra/light/light_shapes.h. See
// src/device/cpu/trace.h for how a ray is traced. Every function here is a
// conversion of layout; none computes.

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

// `transform`'s matrix, for row vectors, as the floats of Embree's
// column-major matrix for column vectors: the same numbers in order, row by
// row. A row-vector matrix M maps p·M; its transpose Mᵀ maps the column
// vector Mᵀ·p to the same point, and Mᵀ stored by columns is M stored by
// rows. Narrowed to float, Embree's precision; see
// include/umbra/math/transform.h.
template <typename From, typename To>
[[nodiscard]] std::array<float, 16> EmbreeMatrix(
    const math::Transformd<From, To>& transform) {
  return math::RowMajor<float>(transform);
}

// `bounds`, a light's shape's in its own space, as Embree's, min and max
// corners, in the same space; Embree's padding fields are 0.
[[nodiscard]] RTCBounds EmbreeBounds(const math::Boxf<math::Light>& bounds);

// Has `ray` traced from `t_min` to `t_max`, both included: its tnear and its
// tfar.
inline void SetRange(RTCRay& ray, math::RayParameter<float> t_min,
                     math::RayParameter<float> t_max) [[clang::nonblocking]] {
  ray.tnear = t_min.Value();
  ray.tfar = t_max.Value();
}

// Where along `ray` its nearest hit so far is: its tfar, which Embree
// shortens to each hit it finds, the same in the space of every instance.
[[nodiscard]] inline math::RayParameter<float> HitParameterOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return math::RayParameter<float>(ray.tfar);
}

// Records `parameter` as the nearest hit so far of the ray in `lane` of the
// packet `rays`, of `count` rays: a user geometry's callback shortens its
// tfar.
inline void SetHitParameter(RTCRayN* rays, unsigned int count,
                            unsigned int lane,
                            math::RayParameter<float> parameter)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = parameter.Value();
}

// Records that something blocks the shadow ray in `lane` of the packet
// `rays`, of `count` rays: Embree reads a tfar of −∞ as occluded.
inline void SetOccluded(RTCRayN* rays, unsigned int count, unsigned int lane)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = -std::numeric_limits<float>::infinity();
}

// Whether something blocks `ray`, a shadow ray that rtcOccluded1 traced: Embree
// then left its tfar at −∞.
[[nodiscard]] inline bool IsOccluded(const RTCRay& ray) [[clang::nonblocking]] {
  return ray.tfar == -std::numeric_limits<float>::infinity();
}

// The lanes of a packet of `count` rays, nonzero where a ray is valid, from
// the mask Embree passes a user geometry's callbacks.
[[nodiscard]] std::span<const int> Lanes(const int* valid UMBRA_LIFETIMEBOUND,
                                         unsigned int count)
    [[clang::nonblocking]];

// The ray Embree passes a user geometry's callbacks, in the geometry's own
// space: Embree has carried it through the instance's inverse transform, so
// its direction may not be of unit length, and its [tnear, tfar] is the range
// of t still open, tfar the nearest hit so far.
[[nodiscard]] inline light::ShapeRay ShapeRayOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return {
      .origin = {ray.org_x, ray.org_y, ray.org_z},
      .direction = {ray.dir_x, ray.dir_y, ray.dir_z},
      .t_min = math::RayParameter<float>(ray.tnear),
      .t_max = math::RayParameter<float>(ray.tfar),
  };
}

// The hit of `shape_hit` on the user primitive `args` intersects, for Embree
// to record: the shape's normal as the geometric normal, in the light's own
// space, and the primitive, geometry and instance ids of `args`. The hit's t
// goes to the ray's tfar, which SetHitParameter sets.
[[nodiscard]] RTCHit HitOf(const light::ShapeHit& shape_hit,
                           const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]];

}  // namespace umbra::ext::embree

UMBRA_ASSUME_NONNULL_END
