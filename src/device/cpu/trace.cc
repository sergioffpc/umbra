// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPU device's trace of one ray through its two-level BVH with Embree,
// on the hot path: no allocation, no lock, every call nonblocking
// (docs/adr/0003-no-allocations-on-the-hot-path.md). See
// src/device/cpu/trace.h for the theory: rays, scenes, instances, motion
// blur and hit records.
//
// How Intersect traces a ray:
//
// 1. With no top level, nothing is committed: the ray meets nothing.
// 2. It fills Embree's RTCRayHit from the ray: origin, direction, [t_min,
//    t_max], time, a mask that sees every geometry, and invalid ids, which
//    stay invalid unless something is hit.
// 3. rtcIntersect1 descends the top level, and the bottom levels of the
//    instances it reaches, and leaves the nearest hit in the record, its
//    distance in tfar.
// 4. A geometry id still invalid is a miss.
// 5. The instance id of the hit indexes the placements, which name the
//    prototype or light and which of its instances was hit.
// 6. The geometric normal Embree gives, in the instance's object space, is
//    carried to world space by the cofactors of the instance's transform at
//    the ray's time, normalized, and turned to face the ray.
//
// IsOccluded traces a shadow ray with rtcOccluded1, which stops at the first
// hit it finds, and reports only whether there was one.

#include "trace.h"

#include <Imath/ImathVec.h>
#include <embree4/rtcore_common.h>
#include <embree4/rtcore_device.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "bvh.h"
#include "umbra/core/safety.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/nonblocking.h"

namespace umbra::device::cpu::internal {
namespace {

// Embree's ray and hit record for `ray`, ready for rtcIntersect1: the ray
// as given, its mask all ones so that every geometry is visible (umbra
// sets no geometry masks), and the geometry and instance ids invalid,
// which is how Embree reports a miss.
RTCRayHit RayHitOf(const Ray& ray) [[clang::nonblocking]] {
  RTCRayHit ray_hit{};
  ray_hit.ray.org_x = ray.origin.x;
  ray_hit.ray.org_y = ray.origin.y;
  ray_hit.ray.org_z = ray.origin.z;
  ray_hit.ray.dir_x = ray.direction.x;
  ray_hit.ray.dir_y = ray.direction.y;
  ray_hit.ray.dir_z = ray.direction.z;
  ray_hit.ray.tnear = ray.t_min;
  ray_hit.ray.tfar = ray.t_max;
  ray_hit.ray.time = ray.time;
  ray_hit.ray.mask = ~0U;
  ray_hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
  ray_hit.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
  return ray_hit;
}

// A transform as Embree gives it in RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR: 12
// floats, the columns one after another. For column vectors, p' = A·p + b:
// the first three columns are A's, the images of the object's X, Y and Z
// axes in world space, unitless, and the last is b, the translation, in
// meters.
struct Columns {
  Imath::V3f x_axis{0.0F};
  Imath::V3f y_axis{0.0F};
  Imath::V3f z_axis{0.0F};
  Imath::V3f translation{0.0F};
};
static_assert(sizeof(Columns) == 12 * sizeof(float));

// The geometric normal `normal`, in the object space of the instance a ray
// met at `time` in `top`, in world space, of unit length, facing
// `direction`, so that a two-sided surface shows the side the ray came
// from. `normal` need not be of unit length: Embree's is not.
Imath::V3f WorldNormal(RTCScene top, unsigned int instance, float time,
                       const Imath::V3f& normal, const Imath::V3f& direction)
    [[clang::nonblocking]] {
  // The instance's object-to-world transform, column-major for column
  // vectors: its columns are the images of the X, Y and Z axes.
  Columns columns;
  rtcGetGeometryTransformFromScene(top, instance, time,
                                   RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR, &columns);
  const Imath::V3f& x_axis = columns.x_axis;
  const Imath::V3f& y_axis = columns.y_axis;
  const Imath::V3f& z_axis = columns.z_axis;
  // Normals transform by the cofactor matrix of the linear part A, its
  // inverse transpose times det A (see include/umbra/device/transforms.h).
  // For A with columns a, b and c, the cofactor matrix's columns are b×c,
  // c×a and a×b, so the normal is n_x·(b×c) + n_y·(c×a) + n_z·(a×b): three
  // cross products and no division on the hot path. det A's scale, and its
  // sign when A mirrors, are lost as the normal is normalized and faces the
  // ray.
  const Imath::V3f world =
      ((normal.x * y_axis.cross(z_axis)) + (normal.y * z_axis.cross(x_axis)) +
       (normal.z * x_axis.cross(y_axis)))
          .normalized();
  return world.dot(direction) > 0.0F ? -world : world;
}

// The material of the triangle `primitive` of the prototype `placement`
// places: the first of its materials when it gives none per triangle; none
// when it has none, or the index is out of range.
std::optional<device::MaterialId> MaterialOf(const Placement& placement,
                                             std::uint32_t primitive)
    [[clang::nonblocking]] {
  const std::span<const std::uint32_t> per_triangle =
      placement.triangle_materials;
  std::size_t index = 0;
  if (!per_triangle.empty()) {
    if (primitive >= per_triangle.size()) {
      return std::nullopt;
    }
    index = per_triangle.subspan(primitive, 1).front();
  }
  if (index >= placement.materials.size()) {
    return std::nullopt;
  }
  return placement.materials.subspan(index, 1).front();
}

}  // namespace

std::optional<Hit> Intersect(RTCScene UMBRA_NULLABLE top,
                             std::span<const Placement> placements,
                             const Ray& ray) [[clang::nonblocking]] {
  if (top == nullptr) {
    return std::nullopt;
  }
  RTCRayHit ray_hit = RayHitOf(ray);
  // Default intersect arguments: the closest hit, with no filter function.
  rtcIntersect1(top, &ray_hit, nullptr);
  if (ray_hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
    return std::nullopt;
  }
  // The instance id is the index of its placement, as TopLevel attached
  // it. at() may throw: the hardened span checks the bounds and aborts.
  const Placement& placement =
      placements.subspan(ray_hit.hit.instID[0], 1).front();
  const bool prototype = placement.kind == HitKind::kPrototype;
  return Hit{
      .kind = placement.kind,
      .id = placement.id,
      .instance = placement.instance,
      // A light's user geometry has one primitive.
      .primitive = prototype ? ray_hit.hit.primID : 0U,
      // Embree shortened tfar to the hit, in units of the ray's direction,
      // the same in object and in world space.
      .distance = ray_hit.ray.tfar,
      // At the ray's time: the transform of an instance that moves.
      .normal =
          WorldNormal(top, ray_hit.hit.instID[0], ray.time,
                      {ray_hit.hit.Ng_x, ray_hit.hit.Ng_y, ray_hit.hit.Ng_z},
                      ray.direction),
      .material =
          prototype ? MaterialOf(placement, ray_hit.hit.primID) : std::nullopt,
  };
}

bool IsOccluded(RTCScene UMBRA_NULLABLE top, const device::ShadowRay& ray)
    [[clang::nonblocking]] {
  if (top == nullptr) {
    return false;
  }
  RTCRay shadow{};
  shadow.org_x = ray.origin.x;
  shadow.org_y = ray.origin.y;
  shadow.org_z = ray.origin.z;
  shadow.dir_x = ray.direction.x;
  shadow.dir_y = ray.direction.y;
  shadow.dir_z = ray.direction.z;
  shadow.tnear = 0.0F;
  shadow.tfar = ray.t_max;
  shadow.time = ray.time;
  shadow.mask = ~0U;
  // Default occluded arguments: any hit, with no filter function. Embree
  // sets tfar to -∞ when the ray meets something.
  rtcOccluded1(top, &shadow, nullptr);
  return shadow.tfar < 0.0F;
}

}  // namespace umbra::device::cpu::internal
