// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversions between Embree's types and umbra's. See
// include/umbra/ext/embree/conversions.h for what each one means. The CPU
// device uses them in src/device/cpu/trace.h.
//
// How:
// 1. Each conversion copies field by field.
// 2. The lanes of a packet are a span over Embree's valid mask.

#include "umbra/ext/embree/conversions.h"

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_ray.h>

#include <span>

#include "umbra/core/safety.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/box.h"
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

math::Boxf<math::World> WorldBox(const RTCBounds& bounds) {
  return {
      {bounds.lower_x, bounds.lower_y, bounds.lower_z},
      {bounds.upper_x, bounds.upper_y, bounds.upper_z},
  };
}

std::span<const int> Lanes(const int* valid, unsigned int count)
    [[clang::nonblocking]] {
  // SAFETY: Embree passes a valid mask of one int per ray of the packet.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {valid, count};
  UMBRA_UNSAFE_BUFFER_END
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
  // The instance the ray is in, from Embree's instancing stack. The stack is
  // one level deep in the CPU device's two-level BVH.
  hit.instID[0] = args.context->instID[0];
  return hit;
}

}  // namespace umbra::ext::embree
