// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Conversions between Embree's types and umbra's. They cover matrices, the
// range of t a ray is traced over, the time a ray is cast at, the lanes of a
// packet of rays, and the bounds and ray packets of a user geometry's
// callbacks.
//
// The ray parameter t says where along a ray something lies. Embree holds it
// as a float, in tnear and tfar. Both count lengths of the ray's direction,
// whatever that length is. The functions here take and give umbra's type for
// t, a math::RayParameter (include/umbra/base/math/ray.h). No caller thus reads
// or writes the raw number. The functions that every ray calls are inline.
//
// Embree takes the time of a ray as a float: 0 when the shutter opens, 1
// when it closes. It interpolates the motion steps of what moves at that
// time. The functions here take umbra's type for it, a
// quantity::ShutterFraction (include/umbra/base/quantity/shutter_time.h).
//
// A user geometry is how the CPU device's shaped lights enter Embree's BVHs.
// Embree asks the user geometry for its primitive's bounds. Embree then calls
// it with packets of rays, in light space, the light's own frame. The CPU
// device intersects them with the lights' analytic shapes. It converts the
// shapes' rays and hits itself, in src/device/cpu/bvh.cc. See
// src/device/cpu/trace.h for how a ray is traced. Every function here
// converts a layout, and none computes.

#pragma once

#include <embree4/rtcore_common.h>
#include <embree4/rtcore_ray.h>
#include <embree4/rtcore_scene.h>

#include <array>
#include <limits>
#include <span>

#include "umbra/base/bridge/embree/nonblocking.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/shutter_time.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::embree {

// `transform`'s matrix as the 16 floats of Embree's column-major matrix. The
// floats are the same numbers in the same order, row by row. umbra's matrix M
// acts on row vectors, as p·M. Embree's acts on column vectors, and its
// matrix is the transpose Mᵀ, as Mᵀ·p. Mᵀ stored by columns is M stored by
// rows. The numbers narrow to float, Embree's precision. See
// include/umbra/base/math/transform.h.
template <typename From, typename To>
[[nodiscard]] std::array<float, 16> EmbreeMatrix(
    const math::Transformd<From, To>& transform) {
  return math::RowMajor<float>(transform);
}

// `bounds`, the box around a light's shape in light space, as Embree's
// bounds. The min and max corners stay in light space. Embree's padding
// fields are 0.
[[nodiscard]] RTCBounds EmbreeBounds(const math::Boxf<math::Light>& bounds);

// The box that Embree's `bounds` of a scene of instances hold, in the world.
// Embree gives an empty scene a box whose min corner lies above its max.
[[nodiscard]] math::Boxf<math::World> WorldBox(const RTCBounds& bounds);

// Sets the range `ray` is traced over: tnear to `t_min` and tfar to `t_max`.
// Both ends are included.
inline void SetRange(RTCRay& ray, math::RayParameter<float> t_min,
                     math::RayParameter<float> t_max) [[clang::nonblocking]] {
  ray.tnear = t_min.Value();
  ray.tfar = t_max.Value();
}

// Sets when `ray` is cast. Embree takes the time as the fraction of the
// shutter: 0 at its open, 1 at its close.
inline void SetTime(RTCRay& ray, quantity::ShutterFraction time)
    [[clang::nonblocking]] {
  ray.time = time.Value();
}

// The transform to the world of the instance `instance` of `scene`, a
// committed scene of instances, at `time`. Embree takes the time as the
// fraction of the shutter, and interpolates the instance's motion steps at
// it. `Space` is the space the instance places: object space for a
// prototype, light space for a light.
//
// Embree's column-major 4×4 matrix for column vectors equals, number for
// number, umbra's row-vector matrix row by row. A Transform holds that
// matrix as its bytes (include/umbra/base/math/transform.h).
template <typename Space>
[[nodiscard]] inline math::Transformf<Space, math::World> InstanceToWorld(
    RTCScene scene, unsigned int instance, quantity::ShutterFraction time)
    [[clang::nonblocking]] {
  math::Transformf<Space, math::World> to_world;
  rtcGetGeometryTransformFromScene(scene, instance, time.Value(),
                                   RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, &to_world);
  return to_world;
}

// Where along `ray` its nearest hit so far lies: the ray's tfar. Embree
// shortens tfar to each hit it finds. The value is the same in the space of
// every instance.
[[nodiscard]] inline math::RayParameter<float> HitParameterOf(const RTCRay& ray)
    [[clang::nonblocking]] {
  return math::RayParameter<float>(ray.tfar);
}

// Records `parameter` as the nearest hit so far of the ray in `lane`. The
// packet `rays` holds `count` rays. A user geometry's callback shortens the
// ray's tfar this way.
inline void SetHitParameter(RTCRayN* rays, unsigned int count,
                            unsigned int lane,
                            math::RayParameter<float> parameter)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = parameter.Value();
}

// Records that something blocks the shadow ray in `lane`. The packet `rays`
// holds `count` rays. Embree reads a tfar of −∞ as occluded.
inline void SetOccluded(RTCRayN* rays, unsigned int count, unsigned int lane)
    [[clang::nonblocking]] {
  RTCRayN_tfar(rays, count, lane) = -std::numeric_limits<float>::infinity();
}

// The rays that an RTCRayHit8 holds, one per lane.
inline constexpr unsigned int kPacketRays = 8;

// `packet` as Embree's functions of any number of rays take it.
[[nodiscard]] inline RTCRayHitN* LanesOf(RTCRayHit8& packet UMBRA_LIFETIMEBOUND)
    [[clang::nonblocking]] {
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): Embree lays an
  // RTCRayHit8 out as an RTCRayHitN of 8 rays.
  return reinterpret_cast<RTCRayHitN*>(&packet);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
}

// Puts the ray and the hit of `ray_hit` in `lane` of `packet`. The lane is
// below kPacketRays.
inline void SetRayHit(RTCRayHit8& packet, unsigned int lane,
                      const RTCRayHit& ray_hit) [[clang::nonblocking]] {
  RTCRayN* const rays = RTCRayHitN_RayN(LanesOf(packet), kPacketRays);
  const RTCRay& ray = ray_hit.ray;
  RTCRayN_org_x(rays, kPacketRays, lane) = ray.org_x;
  RTCRayN_org_y(rays, kPacketRays, lane) = ray.org_y;
  RTCRayN_org_z(rays, kPacketRays, lane) = ray.org_z;
  RTCRayN_tnear(rays, kPacketRays, lane) = ray.tnear;
  RTCRayN_dir_x(rays, kPacketRays, lane) = ray.dir_x;
  RTCRayN_dir_y(rays, kPacketRays, lane) = ray.dir_y;
  RTCRayN_dir_z(rays, kPacketRays, lane) = ray.dir_z;
  RTCRayN_time(rays, kPacketRays, lane) = ray.time;
  RTCRayN_tfar(rays, kPacketRays, lane) = ray.tfar;
  RTCRayN_mask(rays, kPacketRays, lane) = ray.mask;
  RTCRayN_id(rays, kPacketRays, lane) = ray.id;
  RTCRayN_flags(rays, kPacketRays, lane) = ray.flags;
  rtcCopyHitToHitN(RTCRayHitN_HitN(LanesOf(packet), kPacketRays), &ray_hit.hit,
                   kPacketRays, lane);
}

// The ray and the hit in `lane` of `packet`. The lane is below kPacketRays.
[[nodiscard]] inline RTCRayHit RayHitIn(RTCRayHit8& packet, unsigned int lane)
    [[clang::nonblocking]] {
  return rtcGetRayHitFromRayHitN(LanesOf(packet), kPacketRays, lane);
}

// Whether something blocks `ray`, a shadow ray that rtcOccluded1 traced.
// Embree sets the tfar of a blocked ray to −∞.
[[nodiscard]] inline bool IsOccluded(const RTCRay& ray) [[clang::nonblocking]] {
  return ray.tfar == -std::numeric_limits<float>::infinity();
}

// The lanes of a packet of `count` rays, from the mask `valid` that Embree
// passes a user geometry's callbacks. A lane is nonzero where its ray is
// valid.
[[nodiscard]] std::span<const int> Lanes(const int* valid UMBRA_LIFETIMEBOUND,
                                         unsigned int count)
    [[clang::nonblocking]];

}  // namespace umbra::base::bridge::embree

UMBRA_ASSUME_NONNULL_END
