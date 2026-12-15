// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversions between Embree's types and umbra's. See
// include/umbra/ext/embree/conversions.h for what each means; the CPU
// device's use of them is in src/device/cpu/trace.h.
//
// How: each converts field by field, and the lanes of a packet are a span
// over Embree's valid mask.

#include "umbra/ext/embree/conversions.h"

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_ray.h>

#include <span>

#include "umbra/core/safety.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/box.h"
#include "umbra/math/ray.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::ext::embree {

RTCBounds EmbreeBounds(const math::Boxf<math::Light>& bounds) {
  return {
      .lower_x = bounds.Min().x(),
      .lower_y = bounds.Min().y(),
      .lower_z = bounds.Min().z(),
      .align0 = 0.0F,
      .upper_x = bounds.Max().x(),
      .upper_y = bounds.Max().y(),
      .upper_z = bounds.Max().z(),
      .align1 = 0.0F,
  };
}

std::span<const int> Lanes(const int* valid, unsigned int count)
    [[clang::nonblocking]] {
  // SAFETY: Embree passes a valid mask of one int per ray of the packet.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {valid, count};
  UMBRA_UNSAFE_BUFFER_END
}

light::ShapeRay ShapeRayOf(const RTCRay& ray) [[clang::nonblocking]] {
  return {
      .origin = {ray.org_x, ray.org_y, ray.org_z},
      .direction = {ray.dir_x, ray.dir_y, ray.dir_z},
      .t_min = math::RayParameter<float>(ray.tnear),
      .t_max = math::RayParameter<float>(ray.tfar),
  };
}

RTCHit HitOf(const light::ShapeHit& shape_hit,
             const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]] {
  RTCHit hit{};
  const math::Vectorf<math::Light> normal = shape_hit.normal.AsVector();
  hit.Ng_x = normal.x();
  hit.Ng_y = normal.y();
  hit.Ng_z = normal.z();
  hit.primID = args.primID;
  hit.geomID = args.geomID;
  // The instance the ray is in, from Embree's instancing stack: one level
  // deep in the CPU device's two-level BVH.
  hit.instID[0] = args.context->instID[0];
  return hit;
}

}  // namespace umbra::ext::embree
