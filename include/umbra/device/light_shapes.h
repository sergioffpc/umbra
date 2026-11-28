// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The shapes of the lights that have one (sphere, rect, disk and cylinder),
// as rays see them in the light's own space: the box that bounds each, and
// where a ray first meets it. These functions are single-source, so that
// the CPU devices and the GPU devices see the same shapes; they are on the
// hot path, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#ifndef UMBRA_DEVICE_LIGHT_SHAPES_H_
#define UMBRA_DEVICE_LIGHT_SHAPES_H_

#include <Imath/ImathBox.h>
#include <Imath/ImathVec.h>

#include <cmath>
#include <cstdint>
#include <optional>
#include <variant>

#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"
#include "umbra/device/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The shapes a light can have that rays meet.
enum class LightShapeKind : std::uint8_t {
  // A sphere, around the origin.
  kSphere,
  // A rectangle in the XY plane, centered on the origin.
  kRect,
  // A disk in the XY plane, centered on the origin.
  kDisk,
  // A cylinder along the X axis, centered on the origin, without caps.
  kCylinder,
};

// A light's shape, in meters: a sphere, a disk or a cylinder has a radius,
// a rect a width along X and a height along Y, and a cylinder a length
// along X. The sizes a shape does not have are 0.
struct LightShape {
  LightShapeKind kind = LightShapeKind::kSphere;
  float radius = 0.0F;
  float width = 0.0F;
  float height = 0.0F;
  float length = 0.0F;
};

// The shape of a light with `shape` that rays meet, or none for a distant
// light, a dome or a portal. Host code: a device converts its lights'
// shapes as it commits them.
[[nodiscard]] inline std::optional<LightShape> ShapeOf(
    const Light::Shape& shape) {
  if (const auto* sphere = std::get_if<Light::Sphere>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kSphere,
        .radius = static_cast<float>(sphere->radius),
    };
  }
  if (const auto* rect = std::get_if<Light::Rect>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kRect,
        .width = static_cast<float>(rect->width),
        .height = static_cast<float>(rect->height),
    };
  }
  if (const auto* disk = std::get_if<Light::Disk>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kDisk,
        .radius = static_cast<float>(disk->radius),
    };
  }
  if (const auto* cylinder = std::get_if<Light::Cylinder>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kCylinder,
        .radius = static_cast<float>(cylinder->radius),
        .length = static_cast<float>(cylinder->length),
    };
  }
  return std::nullopt;
}

// A ray in a light's own space, in meters: its direction need not be of unit
// length, and the distances along it are in units of its direction. It meets
// what lies from t_min to t_max, both included.
struct ShapeRay {
  Imath::V3f origin{0.0F};
  Imath::V3f direction{0.0F};
  float t_min = 0.0F;
  float t_max = 0.0F;
};

// The distance of a ray that meets nothing.
inline constexpr float kNoHit = __builtin_huge_valf();

// Where a ray first meets a shape: the distance along it, kNoHit when it
// meets nothing, and the shape's unit normal there, which points out of a
// sphere or a cylinder, and towards -Z, the side it emits from, on a rect
// or a disk, whichever side the ray comes from.
struct ShapeHit {
  float distance = kNoHit;
  Imath::V3f normal{0.0F};
};

// Whether `hit` meets the shape.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsHit(const ShapeHit& hit)
    UMBRA_NONBLOCKING {
  return hit.distance != kNoHit;
}

namespace light_shapes_internal {

// The point of `ray` at `distance` along it.
UMBRA_HOST_DEVICE inline Imath::V3f At(const ShapeRay& ray,
                                       float distance) UMBRA_NONBLOCKING {
  return ray.origin + (distance * ray.direction);
}

// `distance` when it is within the ray's range, or kNoHit.
UMBRA_HOST_DEVICE inline float InRange(float distance,
                                       const ShapeRay& ray) UMBRA_NONBLOCKING {
  return distance >= ray.t_min && distance <= ray.t_max ? distance : kNoHit;
}

// The first of `near_t` and `far_t`, near_t <= far_t, within the ray's
// range, or kNoHit.
UMBRA_HOST_DEVICE inline float FirstInRange(
    float near_t, float far_t, const ShapeRay& ray) UMBRA_NONBLOCKING {
  const float near_in = InRange(near_t, ray);
  return near_in != kNoHit ? near_in : InRange(far_t, ray);
}

// The distances, near first, at which a ray o + t·d meets the points at
// `radius` from an axis or a center, given d·d, o·d, o·o and the square of
// the closest the ray comes to it. That closest distance keeps the
// discriminant accurate for rays far from the shape (Haines et al.,
// "Precision Improvements for Ray/Sphere Intersection", Ray Tracing Gems,
// 2019). Both are kNoHit when the ray misses it.
struct Roots {
  float near_t = kNoHit;
  float far_t = kNoHit;
};

UMBRA_HOST_DEVICE inline Roots QuadricRoots(float dir_dir, float org_dir,
                                            float org_org, float closest_sq,
                                            float radius) UMBRA_NONBLOCKING {
  const float radius_sq = radius * radius;
  const float discriminant = dir_dir * (radius_sq - closest_sq);
  if (dir_dir == 0.0F || discriminant < 0.0F) {
    return {};
  }
  const float half_b = -org_dir;
  const float root = half_b + std::copysign(std::sqrt(discriminant), half_b);
  if (root == 0.0F) {
    return {};
  }
  const float first = (org_org - radius_sq) / root;
  const float second = root / dir_dir;
  return first <= second ? Roots{.near_t = first, .far_t = second}
                         : Roots{.near_t = second, .far_t = first};
}

UMBRA_HOST_DEVICE inline ShapeHit IntersectSphere(
    const ShapeRay& ray, float radius) UMBRA_NONBLOCKING {
  const float dir_dir = ray.direction.dot(ray.direction);
  const float org_dir = ray.origin.dot(ray.direction);
  const Imath::V3f closest =
      dir_dir == 0.0F ? ray.origin : At(ray, -org_dir / dir_dir);
  const Roots roots = QuadricRoots(dir_dir, org_dir, ray.origin.dot(ray.origin),
                                   closest.dot(closest), radius);
  const float distance = FirstInRange(roots.near_t, roots.far_t, ray);
  if (distance == kNoHit) {
    return {};
  }
  return {.distance = distance, .normal = At(ray, distance) / radius};
}

// Where a ray meets the XY plane, within its range, or kNoHit; a ray
// parallel to it never does.
UMBRA_HOST_DEVICE inline float PlaneDistance(const ShapeRay& ray)
    UMBRA_NONBLOCKING {
  if (ray.direction.z == 0.0F) {
    return kNoHit;
  }
  const float distance = -ray.origin.z / ray.direction.z;
  return FirstInRange(distance, distance, ray);
}

UMBRA_HOST_DEVICE inline ShapeHit IntersectRect(
    const ShapeRay& ray, float width, float height) UMBRA_NONBLOCKING {
  const float distance = PlaneDistance(ray);
  if (distance == kNoHit) {
    return {};
  }
  const Imath::V3f point = At(ray, distance);
  if (std::fabs(point.x) > 0.5F * width || std::fabs(point.y) > 0.5F * height) {
    return {};
  }
  return {.distance = distance, .normal = {0.0F, 0.0F, -1.0F}};
}

UMBRA_HOST_DEVICE inline ShapeHit IntersectDisk(
    const ShapeRay& ray, float radius) UMBRA_NONBLOCKING {
  const float distance = PlaneDistance(ray);
  if (distance == kNoHit) {
    return {};
  }
  const Imath::V3f point = At(ray, distance);
  if ((point.x * point.x) + (point.y * point.y) > radius * radius) {
    return {};
  }
  return {.distance = distance, .normal = {0.0F, 0.0F, -1.0F}};
}

// The cylinder's hit at `distance`, when it lies within its length.
UMBRA_HOST_DEVICE inline ShapeHit CylinderHitAt(
    const ShapeRay& ray, float distance,
    const LightShape& shape) UMBRA_NONBLOCKING {
  if (distance == kNoHit) {
    return {};
  }
  const Imath::V3f point = At(ray, distance);
  if (std::fabs(point.x) > 0.5F * shape.length) {
    return {};
  }
  return {
      .distance = distance,
      .normal = {0.0F, point.y / shape.radius, point.z / shape.radius},
  };
}

UMBRA_HOST_DEVICE inline ShapeHit IntersectCylinder(
    const ShapeRay& ray, const LightShape& shape) UMBRA_NONBLOCKING {
  // Across the axis, the cylinder is a circle in YZ: the ray seen along X.
  const ShapeRay across{
      .origin = {0.0F, ray.origin.y, ray.origin.z},
      .direction = {0.0F, ray.direction.y, ray.direction.z},
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const float dir_dir = across.direction.dot(across.direction);
  const float org_dir = across.origin.dot(across.direction);
  const Imath::V3f closest =
      At(across, dir_dir == 0.0F ? 0.0F : -org_dir / dir_dir);
  const Roots roots =
      QuadricRoots(dir_dir, org_dir, across.origin.dot(across.origin),
                   closest.dot(closest), shape.radius);
  // The nearer root may lie beyond the cylinder's ends, and the farther one
  // on its inside.
  const ShapeHit near_hit =
      CylinderHitAt(ray, InRange(roots.near_t, ray), shape);
  return IsHit(near_hit) ? near_hit
                         : CylinderHitAt(ray, InRange(roots.far_t, ray), shape);
}

}  // namespace light_shapes_internal

// The box that bounds `shape`.
UMBRA_HOST_DEVICE [[nodiscard]] inline Imath::Box3f BoundsOf(
    const LightShape& shape) UMBRA_NONBLOCKING {
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return {Imath::V3f(-shape.radius), Imath::V3f(shape.radius)};
    case LightShapeKind::kRect:
      return {
          Imath::V3f(-0.5F * shape.width, -0.5F * shape.height, 0.0F),
          Imath::V3f(0.5F * shape.width, 0.5F * shape.height, 0.0F),
      };
    case LightShapeKind::kDisk:
      return {
          Imath::V3f(-shape.radius, -shape.radius, 0.0F),
          Imath::V3f(shape.radius, shape.radius, 0.0F),
      };
    case LightShapeKind::kCylinder:
      return {
          Imath::V3f(-0.5F * shape.length, -shape.radius, -shape.radius),
          Imath::V3f(0.5F * shape.length, shape.radius, shape.radius),
      };
  }
  return {Imath::V3f(0.0F), Imath::V3f(0.0F)};
}

// Where `ray` first meets `shape`, within its range.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShapeHit Intersect(
    const LightShape& shape, const ShapeRay& ray) UMBRA_NONBLOCKING {
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return light_shapes_internal::IntersectSphere(ray, shape.radius);
    case LightShapeKind::kRect:
      return light_shapes_internal::IntersectRect(ray, shape.width,
                                                  shape.height);
    case LightShapeKind::kDisk:
      return light_shapes_internal::IntersectDisk(ray, shape.radius);
    case LightShapeKind::kCylinder:
      return light_shapes_internal::IntersectCylinder(ray, shape);
  }
  return {};
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_LIGHT_SHAPES_H_
