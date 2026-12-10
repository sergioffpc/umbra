// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The conversions between Embree's types and umbra's. See
// include/umbra/ext/embree/conversions.h for what each means; the CPU
// device's use of them is in src/device/cpu/trace.h.
//
// How: each converts field by field. The matrix is umbra's row-major
// numbers (math::imath::RowMajor), and the lanes of a packet a span over
// Embree's valid mask.

#include "umbra/ext/embree/conversions.h"

#include <Imath/ImathBox.h>
#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <embree4/rtcore_common.h>
#include <embree4/rtcore_geometry.h>
#include <embree4/rtcore_ray.h>

#include <array>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/light_shapes.h"
#include "umbra/math/transform.h"

namespace umbra::ext::embree {

std::array<float, 16> EmbreeMatrix(const Imath::M44d& matrix) {
  return math::imath::RowMajor<float>(matrix);
}

RTCBounds EmbreeBounds(const Imath::Box3f& bounds) {
  return {
      .lower_x = bounds.min.x,
      .lower_y = bounds.min.y,
      .lower_z = bounds.min.z,
      .align0 = 0.0F,
      .upper_x = bounds.max.x,
      .upper_y = bounds.max.y,
      .upper_z = bounds.max.z,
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

device::ShapeRay ShapeRayOf(const RTCRay& ray) [[clang::nonblocking]] {
  return {
      .origin = {ray.org_x, ray.org_y, ray.org_z},
      .direction = {ray.dir_x, ray.dir_y, ray.dir_z},
      .t_min = ray.tnear,
      .t_max = ray.tfar,
  };
}

RTCHit HitOf(const device::ShapeHit& shape_hit,
             const RTCIntersectFunctionNArguments& args)
    [[clang::nonblocking]] {
  RTCHit hit{};
  const Imath::V3f normal = shape_hit.normal.ToImath();
  hit.Ng_x = normal.x;
  hit.Ng_y = normal.y;
  hit.Ng_z = normal.z;
  hit.primID = args.primID;
  hit.geomID = args.geomID;
  // The instance the ray is in, from Embree's instancing stack: one level
  // deep in the CPU device's two-level BVH.
  hit.instID[0] = args.context->instID[0];
  return hit;
}

}  // namespace umbra::ext::embree
