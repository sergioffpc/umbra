// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The shapes of the lights that have one: sphere, rect, disk and cylinder.
// This file gives, in the light's own space, the box that bounds each shape
// and where a ray first meets it. The code is single-source, so the CPU and
// the GPU devices see the same shapes. It is on the hot path, and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md). A device
// registers each shape with its ray-tracing library as a user geometry.
// BoundsOf gives the shape's box, and Intersect its hits
// (src/device/cpu/trace.h, src/device/gpu/backend/pipeline.h).
//
// Camera rays see every light, so a ray can hit one. No light chooses the rays
// that see it (include/umbra/contract/prim/light.h). UsdLux defines each shape
// in the light's own space, in meters, centered on the origin:
//
// - a sphere of radius R;
// - a rect of width W along X and height H along Y, in the XY plane;
// - a disk of radius R in the XY plane;
// - a cylinder of radius R and length ℓ along X, without caps.
//
// A rect and a disk emit from their −Z side only. A sphere and a cylinder emit
// from their whole surface. A point is a sphere shrunk to its center. A distant
// light and a dome are infinitely far, and a portal emits nothing. None of
// these has a shape that a ray meets.
//
// Rays in the light's space. A device carries the ray into the light's space
// by the inverse of the light's transform. There the ray is o + t·d, with o
// its origin and d its direction. An affine map keeps ratios along a line. So
// the hit at t in the light's space is the hit at the same t in the world, if
// d is not renormalized (include/umbra/base/math/transform.h). That is why d
// may have any length, and t is a base::math::RayParameter, not a distance
// (include/umbra/base/math/ray.h). A unit direction in the world makes t a
// distance in meters in the world, even through a scaled light.
//
// The sphere. The points of the ray at distance R from the center satisfy
// |o + t·d|² = R². That is a quadratic in t:
//
//   a t² + 2 b t + c = 0,   a = d·d,  b = o·d,  c = o·o − R²
//
// Its quarter discriminant is Δ = b² − a c. The ray misses when Δ < 0, since
// there is then no real root. Two precautions keep the roots accurate in float:
//
// - Δ computed as b² − a c cancels catastrophically when the ray starts far
//   from a small sphere. b² and a c are then large and nearly equal. Let
//   p = o − (b / a) d, the point of the ray closest to the center. Then
//   Δ = a (R² − |p|²), which involves only small terms.
// - One of the two roots (−b ± √Δ) / a adds terms of opposite signs, and loses
//   its digits to cancellation too. Let q = −b − sign(b) √Δ, a sum of two terms
//   of the same sign. The roots are t₁ = c / q and t₂ = q / a, both accurate.
//
// The hit is the nearer root within the ray's range [t_min, t_max]. The hit is
// the farther root when the ray starts inside the sphere, or when t_min passes
// the near side. The normal at the hit point x is x / R, outward. Computed as
// o + t·d, x is the difference of two large terms when the ray starts far from
// a small sphere. It can round to 0, which no normal is. So x = p ∓ h d, where
// h² = (R² − |p|²) / a and the near root takes the minus. These two terms are
// small and at right angles, so they cannot cancel.
//
// The cylinder. Seen along its axis X, a cylinder is a circle in YZ. The
// quadratic is the same, with the x of o and d set to 0. A root is a hit only
// if the hit point has |x| ≤ ℓ/2. The cylinder is open, so a ray can pass an
// end at the nearer root, and meet the inside at the farther one. The normal
// is (0, y, z) / R, outward. A ray parallel to the axis never meets the side.
//
// The rect and the disk. A ray meets the plane z = 0 at t = −o_z / d_z. It
// never meets the plane when d_z = 0. The point x = o + t·d is on the rect when
// |x_x| ≤ W/2 and |x_y| ≤ H/2. It is on the disk when x_x² + x_y² ≤ R². The
// normal is −Z whichever side the ray comes from. −Z is the side they emit
// from, and emission is measured against it.
//
// Every boundary is included. A ray hits when it grazes a sphere or a cylinder
// at its tangent, or meets a rect's edge or a disk's rim.
//
// Sources:
// - Eric Haines, Johannes Günther and Tomas Akenine-Möller, "Precision
//   Improvements for Ray/Sphere Intersection", Ray Tracing Gems, Apress,
//   2019. Chapter 7, the discriminant from the closest point, and the
//   roots from q.

#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <variant>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::light {

// The shapes a light can have that rays meet, each centered on the light's
// origin in its own space.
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

// A light's shape, as plain data in float. A device holds it for its
// single-source code, and a GPU's programs read it. A sphere, a disk and a
// cylinder have a radius. A rect has a width along X and a height along Y. A
// cylinder has a length along X. The sizes a shape does not have are 0.
struct LightShape {
  // Which shape it is, and so which of the sizes it reads.
  LightShapeKind kind = LightShapeKind::kSphere;
  // R, of a sphere, a disk or a cylinder.
  base::quantity::Meters<float> radius{0.0F};
  // W, of a rect, along X.
  base::quantity::Meters<float> width{0.0F};
  // H, of a rect, along Y.
  base::quantity::Meters<float> height{0.0F};
  // ℓ, of a cylinder, along X, from end to end.
  base::quantity::Meters<float> length{0.0F};
};
// A program reads it as the host writes it.
static_assert(sizeof(LightShape) == 20);

// Returns the shape that rays meet of a light with `shape`. Returns none for a
// point, a distant light, a dome or a portal. A point is a sphere treated as
// one, or of radius 0. Host code: a device converts its lights'
// shapes as it commits them.
[[nodiscard]] inline std::optional<LightShape> ShapeOf(
    const contract::prim::Light::Shape& shape) {
  namespace prim = contract::prim;
  using base::quantity::Meters;
  if (const auto* const sphere = std::get_if<prim::Light::Sphere>(&shape)) {
    // A sphere of radius 0 is a point, as one treated as a point is.
    if (sphere->kind == prim::SphereKind::kPoint ||
        !(sphere->radius > Meters<double>(0.0))) {
      return std::nullopt;
    }
    return LightShape{
        .kind = LightShapeKind::kSphere,
        .radius = Meters<float>(sphere->radius),
    };
  }
  if (const auto* const rect = std::get_if<prim::Light::Rect>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kRect,
        .width = Meters<float>(rect->width),
        .height = Meters<float>(rect->height),
    };
  }
  if (const auto* const disk = std::get_if<prim::Light::Disk>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kDisk,
        .radius = Meters<float>(disk->radius),
    };
  }
  if (const auto* const cylinder = std::get_if<prim::Light::Cylinder>(&shape)) {
    return LightShape{
        .kind = LightShapeKind::kCylinder,
        .radius = Meters<float>(cylinder->radius),
        .length = Meters<float>(cylinder->length),
    };
  }
  return std::nullopt;
}

// A ray in a light's own space. Its direction need not be of unit length, so
// where it meets a shape is its parameter t (include/umbra/base/math/ray.h). It
// meets what lies from t_min to t_max, both included.
struct ShapeRay {
  // o.
  base::math::Pointf<base::math::Light> origin;
  // d, of any length but 0.
  base::math::Vectorf<base::math::Light> direction;
  // The nearest t at which it may meet the shape.
  base::math::RayParameter<float> t_min{0.0F};
  // The farthest t at which it may meet the shape. kNoHit sets no limit.
  base::math::RayParameter<float> t_max{0.0F};
};

// The t of a ray that meets nothing: +∞. It is farther than any hit, so the
// nearer of two hits is their minimum.
inline constexpr base::math::RayParameter<float> kNoHit(__builtin_huge_valf());

// Where a ray first meets a shape: its t and the shape's unit normal there.
// The normal points out of a sphere or a cylinder. On a rect or a disk, it
// points toward −Z, the side that emits, whichever side the ray comes from.
struct ShapeHit {
  // t; kNoHit for a miss.
  base::math::RayParameter<float> parameter = kNoHit;
  // The normal of the shape there. It is +Z for a miss, since every normal has
  // unit length.
  base::math::Normalf<base::math::Light> normal =
      base::math::Normalf<base::math::Light>::Along({0.0F, 0.0F, 1.0F});
};

// Whether `hit` meets the shape: its t is finite.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsHit(const ShapeHit& hit)
    UMBRA_NONBLOCKING {
  return hit.parameter != kNoHit;
}

namespace light_shapes_internal {

// umbra's math types and quantities, by the names this file's helpers write.
namespace math = base::math;
namespace quantity = base::quantity;

// The point o + t·d of `ray` at t = `parameter`.
UMBRA_HOST_DEVICE inline math::Pointf<math::Light> At(
    const ShapeRay& ray,
    math::RayParameter<float> parameter) UMBRA_NONBLOCKING {
  return ray.origin + (parameter * ray.direction);
}

// The vector from the light's origin, the center of every shape, to `point`.
UMBRA_HOST_DEVICE inline math::Vectorf<math::Light> FromCenter(
    const math::Pointf<math::Light>& point) UMBRA_NONBLOCKING {
  return point - math::Pointf<math::Light>();
}

// −Z, the normal of a rect and of a disk: the side they emit from.
UMBRA_HOST_DEVICE inline math::Normalf<math::Light> AgainstZ()
    UMBRA_NONBLOCKING {
  return math::Normalf<math::Light>::Along({0.0F, 0.0F, -1.0F});
}

// The box from `min` to `max`, its opposite corners.
UMBRA_HOST_DEVICE inline math::Boxf<math::Light> BoxOf(
    const math::Pointf<math::Light>& min,
    const math::Pointf<math::Light>& max) UMBRA_NONBLOCKING {
  return {min, max};
}

// Returns `parameter` when it is within the ray's range, and kNoHit otherwise.
UMBRA_HOST_DEVICE inline math::RayParameter<float> InRange(
    math::RayParameter<float> parameter,
    const ShapeRay& ray) UMBRA_NONBLOCKING {
  if (parameter >= ray.t_min && parameter <= ray.t_max) {
    return parameter;
  }
  return kNoHit;
}

// Returns the first of `near_t` and `far_t` that lies within the ray's range,
// or kNoHit. near_t ≤ far_t.
UMBRA_HOST_DEVICE inline math::RayParameter<float> FirstInRange(
    math::RayParameter<float> near_t, math::RayParameter<float> far_t,
    const ShapeRay& ray) UMBRA_NONBLOCKING {
  const math::RayParameter<float> near_in = InRange(near_t, ray);
  return near_in != kNoHit ? near_in : InRange(far_t, ray);
}

// The two roots of a ray's quadratic against a sphere or a circle. Both are
// kNoHit when the ray misses.
struct Roots {
  // The nearer root, which may be negative, behind the ray's origin.
  math::RayParameter<float> near_t = kNoHit;
  // The farther root, ≥ near_t.
  math::RayParameter<float> far_t = kNoHit;
};

// Returns the t, near first, at which a ray o + t·d meets the points at
// `radius` from an axis or a center. The inputs are a = d·d (`dir_dir`),
// b = o·d (`org_dir`), o·o (`org_org`) and |p|² (`closest_sq`). |p| is the
// closest the ray comes to the axis or the center. The roots follow the file's
// description: Δ = a (R² − |p|²), q = −b − sign(b) √Δ, t₁ = c / q and
// t₂ = q / a. Both are kNoHit when the ray misses, when d is 0, or when R² is
// 0. A shape of no radius has no surface to meet. Its normal there would be
// the zero vector, which no normal is.
UMBRA_HOST_DEVICE inline Roots QuadricRoots(
    float dir_dir, float org_dir, float org_org, float closest_sq,
    quantity::Meters<float> radius) UMBRA_NONBLOCKING {
  // R², an area, and so a number here.
  const float radius_sq = radius.Value() * radius.Value();
  const float discriminant = dir_dir * (radius_sq - closest_sq);
  if (dir_dir == 0.0F || radius_sq == 0.0F || discriminant < 0.0F) {
    return {};
  }
  // q = −b − sign(b) √Δ: the two terms share their sign, so nothing cancels.
  const float half_b = -org_dir;
  const float root = half_b + std::copysign(std::sqrt(discriminant), half_b);
  // q is 0 only when b = 0 and Δ = 0: a ray that starts on the shape, tangent
  // to it, with both roots 0. It counts as a miss, rather than dividing by 0.
  if (root == 0.0F) {
    return {};
  }
  const math::RayParameter<float> first((org_org - radius_sq) / root);
  const math::RayParameter<float> second(root / dir_dir);
  return first <= second ? Roots{.near_t = first, .far_t = second}
                         : Roots{.near_t = second, .far_t = first};
}

// Which of its two roots a ray's hit is at.
enum class Root : std::uint8_t { kNear, kFar };

// Returns the outward normal where a ray along `direction` meets, at `root`,
// the points at `radius` from an axis or a center. Neither `direction` nor
// `radius` is 0. `closest` is p of the file's description, up to rounding: the
// vector from the axis or the center to where the ray comes closest.
UMBRA_HOST_DEVICE inline math::Normalf<math::Light> OutwardNormal(
    const math::Vectorf<math::Light>& closest,
    const math::Vectorf<math::Light>& direction, quantity::Meters<float> radius,
    Root root) UMBRA_NONBLOCKING {
  const float dir_dir = math::Dot(direction, direction);
  // p, without the part along d that rounding leaves. h d could cancel it.
  const math::Vectorf<math::Light> across =
      closest - ((math::Dot(closest, direction) / dir_dir) * direction);
  const float half_chord_sq =
      ((radius.Value() * radius.Value()) - math::Dot(across, across)) / dir_dir;
  const float half_chord = std::sqrt(std::fmax(half_chord_sq, 0.0F));
  return math::Normalf<math::Light>::Along(
      across + ((root == Root::kNear ? -half_chord : half_chord) * direction));
}

// Returns where `ray` first meets the sphere of `radius` around the origin,
// within its range, and the outward normal there.
UMBRA_HOST_DEVICE inline ShapeHit IntersectSphere(
    const ShapeRay& ray, quantity::Meters<float> radius) UMBRA_NONBLOCKING {
  const math::Vectorf<math::Light> origin = FromCenter(ray.origin);
  const float dir_dir = math::Dot(ray.direction, ray.direction);
  const float org_dir = math::Dot(origin, ray.direction);
  // p, the point of the ray closest to the center, at t = −b / a.
  const math::Vectorf<math::Light> closest = FromCenter(
      dir_dir == 0.0F ? ray.origin
                      : At(ray, math::RayParameter<float>(-org_dir / dir_dir)));
  const Roots roots = QuadricRoots(dir_dir, org_dir, math::Dot(origin, origin),
                                   math::Dot(closest, closest), radius);
  const math::RayParameter<float> parameter =
      FirstInRange(roots.near_t, roots.far_t, ray);
  if (parameter == kNoHit) {
    return {};
  }
  return {
      .parameter = parameter,
      .normal =
          OutwardNormal(closest, ray.direction, radius,
                        parameter == roots.near_t ? Root::kNear : Root::kFar),
  };
}

// Returns the t at which a ray meets the XY plane within its range, or kNoHit.
// A ray parallel to the plane never meets it.
UMBRA_HOST_DEVICE inline math::RayParameter<float> PlaneParameter(
    const ShapeRay& ray) UMBRA_NONBLOCKING {
  if (ray.direction.z() == 0.0F) {
    return kNoHit;
  }
  return InRange(math::RayParameter<float>(-ray.origin.z() / ray.direction.z()),
                 ray);
}

// Returns where `ray` meets the rect `width` by `height` in the XY plane,
// edges included, within its range, with the normal −Z.
UMBRA_HOST_DEVICE inline ShapeHit IntersectRect(
    const ShapeRay& ray, quantity::Meters<float> width,
    quantity::Meters<float> height) UMBRA_NONBLOCKING {
  const math::RayParameter<float> parameter = PlaneParameter(ray);
  if (parameter == kNoHit) {
    return {};
  }
  const math::Pointf<math::Light> point = At(ray, parameter);
  if (std::fabs(point.x()) > 0.5F * width.Value() ||
      std::fabs(point.y()) > 0.5F * height.Value()) {
    return {};
  }
  return {.parameter = parameter, .normal = AgainstZ()};
}

// Returns where `ray` meets the disk of `radius` in the XY plane, rim
// included, within its range, with the normal −Z.
UMBRA_HOST_DEVICE inline ShapeHit IntersectDisk(
    const ShapeRay& ray, quantity::Meters<float> radius) UMBRA_NONBLOCKING {
  const math::RayParameter<float> parameter = PlaneParameter(ray);
  if (parameter == kNoHit) {
    return {};
  }
  const math::Pointf<math::Light> point = At(ray, parameter);
  if ((point.x() * point.x()) + (point.y() * point.y()) >
      radius.Value() * radius.Value()) {
    return {};
  }
  return {.parameter = parameter, .normal = AgainstZ()};
}

// Whether `ray` meets the side of a cylinder of `length` at t = `parameter`.
// `parameter` is a root within the ray's range, or kNoHit. The point there
// must lie between the cylinder's ends, both included.
UMBRA_HOST_DEVICE inline bool IsBetweenEnds(
    const ShapeRay& ray, math::RayParameter<float> parameter,
    quantity::Meters<float> length) UMBRA_NONBLOCKING {
  return parameter != kNoHit &&
         std::fabs(At(ray, parameter).x()) <= 0.5F * length.Value();
}

// Returns where `ray` first meets the side of the cylinder `shape`, within its
// range. That is the nearer root if it lies within the length, and else the
// farther root.
UMBRA_HOST_DEVICE inline ShapeHit IntersectCylinder(
    const ShapeRay& ray, const LightShape& shape) UMBRA_NONBLOCKING {
  // Across the axis, the cylinder is a circle in YZ: the ray seen along X.
  const ShapeRay across{
      .origin = {0.0F, ray.origin.y(), ray.origin.z()},
      .direction = {0.0F, ray.direction.y(), ray.direction.z()},
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  };
  const math::Vectorf<math::Light> origin = FromCenter(across.origin);
  const float dir_dir = math::Dot(across.direction, across.direction);
  const float org_dir = math::Dot(origin, across.direction);
  const math::Vectorf<math::Light> closest =
      FromCenter(At(across, math::RayParameter<float>(
                                dir_dir == 0.0F ? 0.0F : -org_dir / dir_dir)));
  const Roots roots = QuadricRoots(dir_dir, org_dir, math::Dot(origin, origin),
                                   math::Dot(closest, closest), shape.radius);
  // The nearer root may lie beyond the cylinder's ends, and the farther one
  // on its inside.
  const bool near =
      IsBetweenEnds(ray, InRange(roots.near_t, ray), shape.length);
  if (!near && !IsBetweenEnds(ray, InRange(roots.far_t, ray), shape.length)) {
    return {};
  }
  return {
      .parameter = near ? roots.near_t : roots.far_t,
      .normal = OutwardNormal(closest, across.direction, shape.radius,
                              near ? Root::kNear : Root::kFar),
  };
}

// Returns the hit of `ray` on `shape`, by the shape's kind (see Intersect).
UMBRA_HOST_DEVICE inline ShapeHit HitOf(const LightShape& shape,
                                        const ShapeRay& ray) UMBRA_NONBLOCKING {
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return IntersectSphere(ray, shape.radius);
    case LightShapeKind::kRect:
      return IntersectRect(ray, shape.width, shape.height);
    case LightShapeKind::kDisk:
      return IntersectDisk(ray, shape.radius);
    case LightShapeKind::kCylinder:
      return IntersectCylinder(ray, shape);
  }
  return {};
}

}  // namespace light_shapes_internal

// Returns the tight box that bounds `shape`, in meters in the light's space.
// The box of a rect or a disk is flat, 0 thick in Z. A device's acceleration
// structure places the box in the world by the light's transform.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Boxf<base::math::Light>
BoundsOf(const LightShape& shape) UMBRA_NONBLOCKING {
  // The farthest the shape reaches from its center, in meters. A point's
  // coordinates are plain numbers.
  const float radius = shape.radius.Value();
  const float half_width = 0.5F * shape.width.Value();
  const float half_height = 0.5F * shape.height.Value();
  const float half_length = 0.5F * shape.length.Value();
  switch (shape.kind) {
    case LightShapeKind::kSphere:
      return light_shapes_internal::BoxOf({-radius, -radius, -radius},
                                          {radius, radius, radius});
    case LightShapeKind::kRect:
      return light_shapes_internal::BoxOf({-half_width, -half_height, 0.0F},
                                          {half_width, half_height, 0.0F});
    case LightShapeKind::kDisk:
      return light_shapes_internal::BoxOf({-radius, -radius, 0.0F},
                                          {radius, radius, 0.0F});
    case LightShapeKind::kCylinder:
      return light_shapes_internal::BoxOf({-half_length, -radius, -radius},
                                          {half_length, radius, radius});
  }
  return light_shapes_internal::BoxOf({}, {});
}

// Returns where `ray` first meets `shape`, within its range, both ends
// included. The hit holds its t and the shape's normal there.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShapeHit Intersect(
    const LightShape& shape, const ShapeRay& ray) UMBRA_NONBLOCKING {
  const ShapeHit hit = light_shapes_internal::HitOf(shape, ray);
  UMBRA_ENSURES(
      !IsHit(hit) || (hit.parameter >= ray.t_min && hit.parameter <= ray.t_max),
      "a root beyond the ray's range is a miss");
  UMBRA_ENSURES(base::math::IsUnitLength(hit.normal),
                "a shape of no radius has no surface, and is never met");
  return hit;
}

}  // namespace umbra::render::backend::light

UMBRA_ASSUME_NONNULL_END
