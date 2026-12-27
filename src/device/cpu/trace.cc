// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The calls to Embree that trace a ray, and the conversion of what Embree finds
// into a Hit. src/device/cpu/trace.h explains rays, scenes, instances, packets
// and motion.
//
// How Intersect traces a ray:
//
// 1. With no TLAS, the device holds nothing, and the ray meets nothing.
// 2. Intersect fills Embree's record of a ray and its hit, RTCRayHit. It holds
//    the origin, the direction, the range [t_min, t_max], the time, and a mask
//    that lets the ray see every geometry. The numbers of the geometry and of
//    the instance start at a value that means none.
// 3. rtcIntersect1 traces the ray. It leaves the nearest hit in the record, and
//    its t in tfar.
// 4. When the number of the geometry still means none, the ray met nothing.
// 5. Otherwise the number of the instance is an index into the placements. The
//    placement names the prototype or the light that the ray met.
// 6. Embree gives the normal in the space of the BLAS. The transform of the
//    instance, at the ray's time, carries it to the world. Then the normal is
//    turned to face the ray.
//
// IntersectPacket takes the same steps for up to 8 rays. Each ray fills one
// lane of Embree's RTCRayHit8. A mask turns off the lanes past the last ray.
// The flag RTC_RAY_QUERY_FLAG_COHERENT tells Embree that the rays are coherent.
// rtcIntersect8 then leaves the nearest hit of each ray in its lane.
//
// IsOccluded fills Embree's ray alone, without a hit. rtcOccluded1 stops at the
// first thing that it finds in the ray's way.
//
// BaseColorOf looks the color up in a table that the commit made, by the id of
// the material or of the light. It checks the id against the size of the table.
//
// All of it runs on the hot path, so every call is nonblocking
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#include "trace.h"

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_device.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>

#include "bvh.h"
#include "held.h"
#include "proto.h"
#include "umbra/base/bridge/embree/conversions.h"
#include "umbra/base/bridge/embree/nonblocking.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/material/base_color.h"

namespace umbra::device::cpu::internal {
namespace {

// `ray` as Embree's. Its mask is all ones, so it sees every geometry. umbra
// sets no geometry masks.
RTCRay RayOf(const Ray& ray) [[clang::nonblocking]] {
  RTCRay traced{};
  traced.org_x = ray.origin.x();
  traced.org_y = ray.origin.y();
  traced.org_z = ray.origin.z();
  traced.dir_x = ray.direction.x();
  traced.dir_y = ray.direction.y();
  traced.dir_z = ray.direction.z();
  base::bridge::embree::SetRange(traced, ray.t_min, ray.t_max);
  base::bridge::embree::SetTime(traced, ray.time);
  traced.mask = ~0U;
  return traced;
}

// Embree's ray and hit record for `ray`, ready to be traced. Its
// geometry and instance ids are invalid. A miss leaves them so.
RTCRayHit RayHitOf(const Ray& ray) [[clang::nonblocking]] {
  RTCRayHit ray_hit{};
  ray_hit.ray = RayOf(ray);
  ray_hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
  ray_hit.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
  return ray_hit;
}

// How the surface at a hit faces the ray that met it.
struct Facing {
  // The geometric normal, in the world, turned to face the ray.
  base::math::Normalf<base::math::World> normal;
  // The side the ray met.
  HitSide side = HitSide::kFront;
};

// How the surface that `ray_hit` met faces `ray`. Embree gives the normal in
// `Space`, the space of the BLAS. Three steps bring it to the world:
// 1. FacingOf brings the normal to length 1, since Embree's has any length.
// 2. The transform of the instance, at the ray's time, carries it to the world
//    by the rule for normals (include/umbra/base/math/transform.h).
// 3. FacingOf turns it to face the ray, so that a two-sided surface shows the
//    side that the ray came from.
//
// A transform that mirrors makes the normal of step 2 point to the other side
// of the surface. That does not matter to a prototype, whose two sides look
// alike. It matters to a light, which emits from one side. So for a light,
// render::backend::light::FacingOf turns the normal back first, and tells which
// side the ray met.
template <typename Space>
Facing FacingOf(RTCScene top, const RTCRayHit& ray_hit, const Ray& ray)
    [[clang::nonblocking]] {
  const auto normal = base::math::Normalf<Space>::Along(
      {ray_hit.hit.Ng_x, ray_hit.hit.Ng_y, ray_hit.hit.Ng_z});
  const base::math::Transformf<Space, base::math::World> to_world =
      base::bridge::embree::InstanceToWorld<Space>(top, ray_hit.hit.instID[0],
                                                   ray.time);
  if constexpr (std::is_same_v<Space, base::math::Light>) {
    const render::backend::light::EmitterFacing facing =
        render::backend::light::FacingOf(to_world, normal, ray.direction);
    return {
        .normal = facing.normal,
        .side = facing.side == render::backend::light::EmitterSide::kBack
                    ? HitSide::kBack
                    : HitSide::kFront,
    };
  } else {
    const base::math::Normalf<base::math::World> world = to_world(normal);
    return {
        .normal = base::math::Dot(world, ray.direction) > 0.0F ? -world : world,
        .side = HitSide::kFront,
    };
  }
}

// The material of the triangle `primitive` of the prototype that
// `placement` places. It is the prototype's first material when the
// prototype gives none per triangle. It is none when the prototype has no
// material, or when the index is out of range.
std::optional<contract::prim::MaterialId> MaterialOf(const Placement& placement,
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

// What `ray` met, from the record `ray_hit` that Embree filled in for it.
// The record holds a hit, not a miss. `top` and `placements` are those the
// ray was traced through.
Hit HitAt(RTCScene top, std::span<const Placement> placements,
          const RTCRayHit& ray_hit, const Ray& ray) [[clang::nonblocking]] {
  // The instance id is the index of its placement, as Tlas attached it.
  // The hardened span checks the bounds of subspan, and aborts when the id
  // is out of range.
  const Placement& placement =
      placements.subspan(ray_hit.hit.instID[0], 1).front();
  const bool prototype =
      std::holds_alternative<contract::prim::PrototypeId>(placement.prim);
  // Embree's normal is in the object's space for a prototype, and in the
  // light's for a light.
  const Facing facing = prototype
                            ? FacingOf<base::math::Object>(top, ray_hit, ray)
                            : FacingOf<base::math::Light>(top, ray_hit, ray);
  return Hit{
      .prim = placement.prim,
      .placement = TlasIndex(ray_hit.hit.instID[0]),
      .side = facing.side,
      // A light's user geometry has one primitive.
      .primitive =
          contract::prim::TriangleIndex(prototype ? ray_hit.hit.primID : 0U),
      .parameter = base::bridge::embree::HitParameterOf(ray_hit.ray),
      .normal = facing.normal,
      .material =
          prototype ? MaterialOf(placement, ray_hit.hit.primID) : std::nullopt,
      .u = ray_hit.hit.u,
      .v = ray_hit.hit.v,
  };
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
  const std::uint64_t start = proto::Now();
  rtcIntersect1(top, &ray_hit, nullptr);
  proto::embree_ticks += proto::Now() - start;
  if (ray_hit.hit.geomID == RTC_INVALID_GEOMETRY_ID) {
    return std::nullopt;
  }
  return HitAt(top, placements, ray_hit, ray);
}

PacketHits IntersectPacket(RTCScene UMBRA_NULLABLE top,
                           std::span<const Placement> placements,
                           std::span<const Ray> rays) [[clang::nonblocking]] {
  UMBRA_DEBUG_ASSERT(rays.size() <= base::bridge::embree::kPacketRays,
                     "a packet has a lane for each ray");
  PacketHits hits;
  if (top == nullptr) {
    return hits;
  }
  // Embree loads the mask and the packet as 32-byte vectors. A lane of the
  // mask is −1 where its ray is valid, and 0 past the last ray.
  alignas(32) std::array<int, base::bridge::embree::kPacketRays> valid{};
  std::ranges::fill(std::span(valid).first(rays.size()), -1);
  RTCRayHit8 packet{};
  unsigned int lane = 0;
  for (const Ray& ray : rays) {
    base::bridge::embree::SetRayHit(packet, lane, RayHitOf(ray));
    ++lane;
  }
  RTCIntersectArguments arguments{};
  rtcInitIntersectArguments(&arguments);
  arguments.flags = RTC_RAY_QUERY_FLAG_COHERENT;
  rtcIntersect8(valid.data(), top, &packet, &arguments);
  lane = 0;
  for (std::optional<Hit>& hit : std::span(hits).first(rays.size())) {
    const RTCRayHit ray_hit = base::bridge::embree::RayHitIn(packet, lane);
    if (ray_hit.hit.geomID != RTC_INVALID_GEOMETRY_ID) {
      hit = HitAt(top, placements, ray_hit, rays.subspan(lane, 1).front());
    }
    ++lane;
  }
  return hits;
}

bool IsOccluded(RTCScene UMBRA_NULLABLE top,
                const render::backend::integrator::ShadowRay& ray,
                base::quantity::ShutterFraction time) [[clang::nonblocking]] {
  if (top == nullptr) {
    return false;
  }
  RTCRay traced = RayOf({
      .origin = ray.origin,
      .direction = ray.direction,
      .time = time,
      .t_min = base::math::RayParameter<float>(0.0F),
      .t_max = base::math::RayParameter<float>(1.0F),
  });
  // Default occlusion arguments: any hit, with no filter function.
  const std::uint64_t start = proto::Now();
  rtcOccluded1(top, &traced, nullptr);
  proto::embree_ticks += proto::Now() - start;
  return base::bridge::embree::IsOccluded(traced);
}

const Placement& PlacementOf(const Held& held, const Hit& hit)
    [[clang::nonblocking]] {
  return std::span(held.placements)
      .subspan(hit.placement.Position(), 1)
      .front();
}

base::colorimetry::Color BaseColorOf(const Held& held, const Hit& hit)
    [[clang::nonblocking]] {
  if (const auto* const light = std::get_if<contract::prim::LightId>(&hit.prim);
      light != nullptr) {
    const auto number = std::to_underlying(*light);
    return number < held.light_colors.size()
               ? std::span(held.light_colors).subspan(number, 1).front()
               : base::colorimetry::Color();
  }
  const base::colorimetry::Color& fallback =
      render::backend::material::kFallbackColor;
  if (!hit.material.has_value()) {
    return fallback;
  }
  const auto material = std::to_underlying(*hit.material);
  return material < held.base_colors.size()
             ? std::span(held.base_colors).subspan(material, 1).front()
             : fallback;
}

}  // namespace umbra::device::cpu::internal
