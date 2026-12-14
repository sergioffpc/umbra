// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions between Embree's types and umbra's: matrices, the bounds and
// rays of a user geometry's callbacks, and the hits they report.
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
#include <span>

#include "umbra/core/safety.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/box.h"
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

// The lanes of a packet of `count` rays, nonzero where a ray is valid, from
// the mask Embree passes a user geometry's callbacks.
[[nodiscard]] std::span<const int> Lanes(const int* valid UMBRA_LIFETIMEBOUND,
                                         unsigned int count)
    [[clang::nonblocking]];

// The ray Embree passes a user geometry's callbacks, in the geometry's own
// space: Embree has carried it through the instance's inverse transform, so
// its direction may not be of unit length, and its [tnear, tfar], in units
// of that direction, is the interval still open, tfar the nearest hit so
// far.
[[nodiscard]] light::ShapeRay ShapeRayOf(const RTCRay& ray)
    [[clang::nonblocking]];

// The hit of `shape_hit` on the user primitive `args` intersects, for Embree
// to record: the shape's normal as the geometric normal, in the light's own
// space, and the primitive, geometry and instance ids of `args`. The hit's
// distance goes to the ray's tfar, which this does not set.
[[nodiscard]] RTCHit HitOf(const light::ShapeHit& shape_hit,
                           const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]];

}  // namespace umbra::ext::embree

UMBRA_ASSUME_NONNULL_END
