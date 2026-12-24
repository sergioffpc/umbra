// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device traces a ray: how it finds the first surface that the ray
// meets. This file owns ray tracing on the CPU: the Embree library, the two
// levels of trees, packets of rays, and geometry that moves. The other files of
// the CPU device point here.
//
// The problem. A ray is a straight line that starts at an origin o and goes
// along a direction d. The parameter t says how far along the ray a point lies,
// in lengths of d (include/umbra/base/math/ray.h). To trace a ray is to find
// the smallest t at which its point lies on a surface, and which surface that
// is. A scene may hold millions of triangles, and a render traces billions of
// rays. So a ray cannot be tested against every triangle.
//
// The solution is a tree of boxes, a bounding volume hierarchy (BVH). A ray
// that misses a box meets nothing inside it, and skips all of it.
// include/umbra/device/memory/accel_update.h explains the tree, and what it
// costs to build one.
//
// Embree. Embree is Intel's library that builds such trees, and traces rays
// through them, on a CPU. umbra gives it geometry in a scene, which is Embree's
// name for a set of geometries under one tree. A CPU device puts three kinds of
// geometry in its scenes:
//
// - triangles, which Embree tests itself;
// - a user geometry, a shape that Embree does not know. Embree asks umbra for
//   the box around it, and calls umbra to test the rays that enter the box;
// - an instance, which shows another scene at some place in this one.
//
// Once a scene has its geometries, committing it builds its tree.
//
// Two levels. A theater may show one chair a thousand times. The device holds
// the triangles of that chair once, and puts BVHs on two levels:
//
// - A BLAS is the BVH of one thing, in that thing's own space
//   (include/umbra/base/math/spaces.h). Each prototype has one, over its
//   triangles. A prototype is geometry that is held once, however often it is
//   shown (include/umbra/render/frontend/delegate/instancer.h). Each light that
//   is a sphere, a rect, a disk or a cylinder has one too, over that one shape.
//   The shape is a user geometry, so the light is a true sphere, and not many
//   small triangles (include/umbra/render/backend/light/light_shapes.h).
// - The TLAS is the one BVH over all the instances, in the world. An instance
//   is a BLAS and a transform, which says where the thing stands
//   (include/umbra/base/math/transform.h).
//
//   TLAS, in the world            BLASes, each in a space of its own
//
//   instance 0 ──┐
//   instance 1 ──┼────────────▶   a chair:     its triangles
//   instance 2 ──┘
//   instance 3 ───────────────▶   the ground:  its triangles
//   instance 4 ───────────────▶   a lamp:      one sphere
//
// A ray's way down. Take a ray that enters the box of instance 0 at t = 2, and
// the box of instance 3 at t = 9:
//
// 1. The ray goes down the TLAS, to the nearest instance whose box it enters.
//    That is instance 0.
// 2. Embree carries the ray into the space of that instance's BLAS, by the
//    inverse of the instance's transform. The new direction d' is not brought
//    back to length 1. So a t means the same point of the ray in both spaces,
//    and nothing has to be converted back.
// 3. The ray goes down the BLAS, and meets a triangle at t = 5. From now on the
//    ray ends at 5: only something nearer can still count.
// 4. Back in the TLAS, the box of instance 3 starts at 9, past the end of the
//    ray. The ray skips it. The hit at t = 5 is the first surface.
//
// In symbols, with M the transform of the instance, the ray of step 2 is
//
//   o' = M⁻¹(o)    d' = M⁻¹(d)
//
// where d', as every vector, leaves out the translation of M.
//
// Packets. A SIMD register of a processor holds several numbers side by side,
// for example 8 floats, each in a lane of its own. One instruction computes on
// all the lanes at once. A ray packet uses this: 8 rays are traced together,
// one per lane. That helps only when the 8 rays want to test the same boxes.
// The camera rays of neighboring pixels do, because they start near one another
// and go almost the same way. Such rays are coherent. A packet holds the camera
// rays of a block of 4 × 2 pixels (src/device/cpu/stages.cc):
//
//   pixels         lanes
//   0 1 2 3   ─▶   │ 0 │ 1 │ 2 │ 3 │ 4 │ 5 │ 6 │ 7 │
//   4 5 6 7
//
// Embree gains more from rays that it is told are coherent. It wraps the packet
// in a frustum, the region that all 8 rays lie in: narrow where they start, and
// wider as they part. When the frustum misses a box, all 8 rays miss it, so one
// test is enough for all of them. Two limits hold:
//
// - Embree uses the frustum only in BVHs of geometry that does not move. It
//   goes through the others ray by ray, or box by box for the whole packet.
// - The gain falls as the rays part. After a bounce, the rays go every way, so
//   the device traces them one by one.
//
// Geometry that moves. A camera's shutter stays open for a while, and what
// moves in that time is smeared in the image. So each ray is cast at a time τ
// of its own, from 0, when the shutter opens, to 1, when it closes
// (include/umbra/render/frontend/delegate/motion.h). The ray has to meet
// everything where it stands at τ. The device knows the points of a moving mesh
// at a few times only, equally spaced over the shutter. These are its motion
// samples, which Embree calls time steps. In between, Embree moves each point
// along a straight line. Here a point moves along x. It has three samples, at
// 0, 1 and 4 m, and a ray is cast at τ = 0.75:
//
//   τ     0           0.5          1
//         ├────────────┼─────◆─────┤
//   x    0 m          1 m  2.5 m  4 m
//
// The ray's time is halfway from the second sample to the third, so the point
// is halfway from 1 m to 4 m, at 2.5 m. An instance that moves has one
// transform per motion sample, and Embree blends their numbers in the same way.
// The boxes of a BVH of moving geometry follow it too, so a ray finds it at any
// time.
//
// In symbols, for N samples p₀, p₁, p₂ and so on, the point at τ lies between
// the samples i and i + 1:
//
//   s = τ·(N − 1)    i = ⌊s⌋    f = s − i
//   p(τ) = (1 − f)·pᵢ + f·pᵢ₊₁
//
// What a hit says. Embree reports these of the first surface:
//
// - its t (tfar);
// - the number of the instance in the TLAS (instID[0]);
// - the number of the geometry in the BLAS (geomID), always 0, since each BLAS
//   holds one geometry;
// - the number of the primitive in that geometry (primID): the triangle's
//   index, or 0 for the one shape of a light;
// - the geometric normal (Ng), of any length, in the space of the BLAS.
//
// The device turns these into a Hit. The number of the instance is an index
// into a table of Placement, filled as the TLAS is built, which names the
// prototype or the light. The normal goes to the world by the rule for normals
// of include/umbra/base/math/transform.h.
//
// Everything here runs on the hot path, and never allocates or locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Ingo Wald, Sven Woop, Carsten Benthin, Gregory S. Johnson and Manfred
//   Ernst, "Embree: A Kernel Framework for Efficient CPU Ray Tracing", ACM
//   Transactions on Graphics 33(4) (SIGGRAPH 2014), 2014,
//   doi:10.1145/2601097.2601199; the kernels and their API.
// - Intel, "Embree API Reference", https://www.embree.org/api.html; instances,
//   time steps, user geometries, ray packets and RTC_RAY_QUERY_FLAG_COHERENT.

#pragma once

#include <embree4/rtcore_device.h>

#include <array>
#include <optional>
#include <span>

#include "bvh.h"
#include "held.h"
#include "umbra/base/bridge/embree/conversions.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/integrator/direct_light.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What `ray` meets first in the TLAS `top`. `placements` holds what each
// instance of `top` places, by instance id, as Tlas::Build returns them. It
// must hold an entry for every instance id of `top`.
//
// Returns none when the ray meets nothing. Returns none too when there is no
// TLAS: before the first commit, or after a commit failed. The hit's normal
// faces the ray. The hit's side says which side of a light the ray met.
//
// Never allocates or locks. Threads may call it at once on the same TLAS.
[[nodiscard]] std::optional<Hit> Intersect(
    RTCScene UMBRA_NULLABLE top, std::span<const Placement> placements,
    const Ray& ray) [[clang::nonblocking]];

// What each ray of a packet meets, in the order of the rays.
using PacketHits =
    std::array<std::optional<Hit>, base::bridge::embree::kPacketRays>;

// What each of `rays` meets first in the TLAS `top`, as Intersect finds it for
// one ray. The rays are coherent: they start near one another, and go almost
// the same way. There are at most base::bridge::embree::kPacketRays of them.
// The hits past the last ray are none.
//
// Never allocates or locks. Threads may call it at once on the same TLAS.
[[nodiscard]] PacketHits IntersectPacket(RTCScene UMBRA_NULLABLE top,
                                         std::span<const Placement> placements,
                                         std::span<const Ray> rays)
    [[clang::nonblocking]];

// Whether `ray`, a shadow ray, meets anything in the TLAS `top` between its two
// ends. `time` is when the ray is cast, within the shutter. The first thing
// found is enough, wherever it lies on the ray. So this costs less than finding
// the nearest. Returns false when there is no TLAS. Never allocates or locks.
[[nodiscard]] bool IsOccluded(RTCScene UMBRA_NULLABLE top,
                              const render::backend::integrator::ShadowRay& ray,
                              base::quantity::ShutterFraction time)
    [[clang::nonblocking]];

// The instance that `hit` met, in `held`'s TLAS since its last commit.
// Never allocates or locks.
[[nodiscard]] const Placement& PlacementOf(const Held& held UMBRA_LIFETIMEBOUND,
                                           const Hit& hit)
    [[clang::nonblocking]];

// The base color of what `hit` met, in linear RGB in ACEScg. Intersect
// found `hit` in `held`'s TLAS since its last commit. The color is one of
// these (include/umbra/render/backend/material/base_color.h):
// - a prototype's material's, resolved at the commit;
// - the fallback material's, for a prototype with no material or an
//   unknown one;
// - a light's own color;
// - black, for an unknown light.
//
// Never allocates or locks.
[[nodiscard]] base::colorimetry::Color BaseColorOf(const Held& held,
                                                   const Hit& hit)
    [[clang::nonblocking]];

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
