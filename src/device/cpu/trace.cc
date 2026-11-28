// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors

#include "trace.h"

#include <Imath/ImathVec.h>
#include <embree4/rtcore_common.h>
#include <embree4/rtcore_device.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <optional>
#include <span>

#include "bvh.h"
#include "umbra/core/safety.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/ext/embree/nonblocking.h"

namespace umbra::device::cpu::internal {
namespace {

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
// floats, the columns one after another.
struct Columns {
  Imath::V3f x_axis{0.0F};
  Imath::V3f y_axis{0.0F};
  Imath::V3f z_axis{0.0F};
  Imath::V3f translation{0.0F};
};
static_assert(sizeof(Columns) == 12 * sizeof(float));

// The geometric normal `normal`, in the object space of the instance a ray
// met at `time` in `top`, in world space, of unit length, facing
// `direction`.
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
  // Normals transform by the inverse transpose, which the cofactors give
  // up to the determinant: its sign is lost as the normal faces the ray.
  // Three cross products of the columns, rather than Imath's inverse and
  // transposed of the matrix, on the hot path: no division, no singular
  // case, and the scale the determinant would give is normalized away.
  const Imath::V3f world =
      ((normal.x * y_axis.cross(z_axis)) + (normal.y * z_axis.cross(x_axis)) +
       (normal.z * x_axis.cross(y_axis)))
          .normalized();
  return world.dot(direction) > 0.0F ? -world : world;
}

}  // namespace

std::optional<Hit> Intersect(RTCScene UMBRA_NULLABLE top,
                             std::span<const Placement> placements,
                             const Ray& ray) [[clang::nonblocking]] {
  if (top == nullptr) {
    return std::nullopt;
  }
  RTCRayHit ray_hit = RayHitOf(ray);
  rtcIntersect1(top, &ray_hit, nullptr);
  if (ray_hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
    return std::nullopt;
  }
  // at() may throw: the hardened span checks the bounds and aborts.
  const Placement& placement =
      placements.subspan(ray_hit.hit.instID[0], 1).front();
  return Hit{
      .kind = placement.kind,
      .id = placement.id,
      .instance = placement.instance,
      .primitive =
          placement.kind == HitKind::kPrototype ? ray_hit.hit.primID : 0U,
      .distance = ray_hit.ray.tfar,
      .normal =
          WorldNormal(top, ray_hit.hit.instID[0], ray.time,
                      {ray_hit.hit.Ng_x, ray_hit.hit.Ng_y, ray_hit.hit.Ng_z},
                      ray.direction),
  };
}

}  // namespace umbra::device::cpu::internal
