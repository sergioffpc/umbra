// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The shapes of the lights that have one, and where a ray first meets each.
// Camera rays see every light. A device gives its ray-tracing library the box
// around each shape (BoundsOf), and the library asks Intersect about each ray
// that enters the box (src/device/cpu/trace.h,
// src/device/gpu/backend/pipeline.h).
//
// The shapes. UsdLux defines four. Each is centered on the origin of light
// space, the light's own frame (include/umbra/base/math/spaces.h), in meters:
//
// - a sphere of radius R;
// - a rect of width W along X and height H along Y, in the plane z = 0;
// - a disk of radius R in the plane z = 0;
// - a cylinder of radius R and length ℓ along X: an open tube, without caps.
//
// A rect and a disk emit from their −Z side only, a sphere and a cylinder from
// their whole outside. Rays meet no other light. A point is a sphere shrunk to
// its center, a distant light and a dome are infinitely far, and a portal emits
// nothing.
//
// The ray. A ray starts at o and goes along d. Its point at the parameter t is
// o + t·d, so t counts lengths of d (include/umbra/base/math/ray.h, which also
// says why d may have any length here). The hit is the smallest t, within the
// ray's range from t_min to t_max, whose point lies on the shape.
//
// The sphere. Let p be the point of the ray that is closest to the center, and
// |p| its distance from the center:
//
//               near       p       far
//   o ●───────────●────────●────────●──────────▶ d
//                   ╲      │
//                   R ╲    │ |p|
//                       ╲  │
//                         ╲● center
//
// 1. When |p| is more than R, the ray passes the sphere by, and misses.
// 2. Otherwise the line to p, half of the ray's way through the sphere, and a
//    radius make a triangle with a right angle at p. By Pythagoras, the half
//    way is √(R² − |p|²) long. For R = 1 m and |p| = 0.6 m, it is 0.8 m.
// 3. The ray meets the sphere that far before p and that far after p. With p at
//    t = 5 and d of length 1, it does at t = 4.2 and at t = 5.8.
// 4. The hit is the nearer of the two within the range. It is the farther one
//    when the ray starts inside the sphere, or when t_min is past the nearer.
//
// As an equation, |o + t·d|² = R². With the dot products a = d·d, b = o·d and
// c = o·o − R² (include/umbra/base/math/direction.h), it is a quadratic in t:
//
//   a t² + 2 b t + c = 0,   t = (−b ± √Δ) / a,   Δ = b² − a c
//
// Keeping the digits. A float keeps about 7 digits. The difference of two large
// numbers that are nearly equal keeps only their last digits, which rounding
// has spoiled. For a sphere of 1 cm seen from 10 km, b² and a·c are both about
// 10⁸ and differ by 10⁻⁴. The code avoids three such differences:
//
// - Δ is computed as a (R² − |p|²), with p = o − (b / a) d. Near a small
//   sphere, both terms are small.
// - One of −b + √Δ and −b − √Δ subtracts. The code computes only the other one,
//   q = −b − sign(b) √Δ. The two t are then c / q and q / a.
// - The normal at a hit x points away from the center: it is x / R. Computed as
//   o + t·d, x can round to 0, which has no direction. So x = p ∓ h d instead,
//   with h² = (R² − |p|²) / a, and the minus for the nearer hit.
//
// The cylinder. Seen along X, the tube is a circle. So the steps of the sphere
// give the two t, with the x of o and of d set to 0. A hit counts only between
// the ends, where |x| ≤ ℓ/2. A ray can enter through an open end, and meet the
// inside at the farther t. The normal is (0, y, z) / R. A ray parallel to the
// axis never meets the tube.
//
// The rect and the disk. The z of the ray's point is o_z + t·d_z. It is 0 at
//
//   t = −o_z / d_z
//
// A ray with d_z = 0 runs along the plane, and misses. The point there is on
// the rect when |x| ≤ W/2 and |y| ≤ H/2, and on the disk when x² + y² ≤ R². The
// normal is −Z, the side that emits, whichever side the ray comes from.
//
// Every boundary counts as a hit: a sphere or a tube that the ray only touches,
// a rect's edge and a disk's rim. The code is single-source, and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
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

// A light's shape, as plain data in float, which a device holds and a GPU's
// programs read. The sizes that a shape does not have are 0.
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
// point, a distant light, a dome or a portal. Host code, which a device runs as
// it commits its lights.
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

// A ray in a light's own space. It meets what lies from t_min to t_max, both
// included.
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

// The two t at which a ray meets a sphere or a circle, the roots of its
// quadratic. Both are kNoHit when the ray misses.
struct Roots {
  // The nearer root, which may be negative, behind the ray's origin.
  math::RayParameter<float> near_t = kNoHit;
  // The farther root, ≥ near_t.
  math::RayParameter<float> far_t = kNoHit;
};

// Returns the t, near first, at which a ray meets the points at `radius` from
// an axis or a center. The inputs are a = d·d (`dir_dir`), b = o·d (`org_dir`),
// o·o (`org_org`) and |p|² (`closest_sq`) of the file's description. The roots
// are c / q and q / a. Both are kNoHit when the ray misses, when d is 0, or
// when R² is 0: a shape of no radius has no surface to meet, and no normal.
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

// Returns where `ray` first meets the cylinder `shape`, within its range: at
// the nearer root if it lies between the ends, and else at the farther one.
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

// Returns the smallest box that holds `shape`, in the light's space. The box of
// a rect or a disk is flat, 0 thick in Z.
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
