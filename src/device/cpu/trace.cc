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
// 6. The geometric normal Embree gives, in the space of the instance's
//    BVH, an object's or a light's, is carried to world space by the
//    instance's transform at the ray's time, and turned to face the ray.
//
// BaseColorOf looks the hit up by id in the colors the commit resolved,
// checking the id against their count.

#include "trace.h"

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_device.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "bvh.h"
#include "held.h"
#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/nonblocking.h"
#include "umbra/material/base_color.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::device::cpu::internal {
namespace {

// Embree's ray and hit record for `ray`, ready for rtcIntersect1: the ray
// as given, its mask all ones so that every geometry is visible (umbra
// sets no geometry masks), and the geometry and instance ids invalid,
// which is how Embree reports a miss.
RTCRayHit RayHitOf(const Ray& ray) [[clang::nonblocking]] {
  RTCRayHit ray_hit{};
  ray_hit.ray.org_x = ray.origin.x();
  ray_hit.ray.org_y = ray.origin.y();
  ray_hit.ray.org_z = ray.origin.z();
  ray_hit.ray.dir_x = ray.direction.x();
  ray_hit.ray.dir_y = ray.direction.y();
  ray_hit.ray.dir_z = ray.direction.z();
  ray_hit.ray.tnear = ray.t_min;
  ray_hit.ray.tfar = ray.t_max;
  ray_hit.ray.time = ray.time;
  ray_hit.ray.mask = ~0U;
  ray_hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
  ray_hit.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
  return ray_hit;
}

// The geometric normal of `ray_hit`, in `Space`, the space of the BVH the
// instance it met places, carried to world space by that instance's
// transform at the ray's time, and turned to face the ray, so that a
// two-sided surface shows the side the ray came from. Embree's normal is
// not of unit length, and is normalized as it becomes a normal; the
// transform carries it by its cofactor matrix (see
// include/umbra/math/transform.h), which flips it when the transform
// mirrors, a flip that turning it to face the ray undoes.
template <typename Space>
math::Normalf<math::World> WorldNormal(RTCScene top, const RTCRayHit& ray_hit,
                                       const Ray& ray) [[clang::nonblocking]] {
  const auto normal = math::Normalf<Space>::Along(
      {ray_hit.hit.Ng_x, ray_hit.hit.Ng_y, ray_hit.hit.Ng_z});
  // Embree's column-major 4×4 matrix for column vectors is, number for
  // number, umbra's row-vector matrix row by row, which a Transform holds
  // as its bytes (include/umbra/math/transform.h).
  math::Transformf<Space, math::World> to_world;
  rtcGetGeometryTransformFromScene(top, ray_hit.hit.instID[0], ray.time,
                                   RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, &to_world);
  const math::Normalf<math::World> world = to_world(normal);
  return math::Dot(world, ray.direction) > 0.0F ? -world : world;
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
      // In the object's space for a prototype, the light's for a light.
      .normal = prototype ? WorldNormal<math::Object>(top, ray_hit, ray)
                          : WorldNormal<math::Light>(top, ray_hit, ray),
      .material =
          prototype ? MaterialOf(placement, ray_hit.hit.primID) : std::nullopt,
  };
}

device::Color BaseColorOf(const Held& held, const Hit& hit)
    [[clang::nonblocking]] {
  if (hit.kind == HitKind::kLight) {
    return hit.id < held.light_colors.size()
               ? std::span(held.light_colors).subspan(hit.id, 1).front()
               : device::Color();
  }
  const device::Color& fallback = material::kFallbackColor;
  if (!hit.material.has_value()) {
    return fallback;
  }
  const auto material = std::to_underlying(*hit.material);
  return material < held.base_colors.size()
             ? std::span(held.base_colors).subspan(material, 1).front()
             : fallback;
}

}  // namespace umbra::device::cpu::internal
