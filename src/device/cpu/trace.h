// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device traces a ray. The device converts the ray to Embree's,
// intersects it with its TLAS, and turns Embree's hit into a Hit. All of it
// runs on the hot path (docs/adr/0003-no-allocations-on-the-hot-path.md).
// This file owns the theory of ray tracing on the CPU with Embree. Every
// other file of the CPU device points here.
//
// A ray is a half-line from an origin o along a direction d. Its points are
// these, for the ray parameter t in [t_min, t_max]:
//
//   r(t) = o + t·d
//
// The origin is in meters, in world space. The parameter t counts lengths
// of d, and d need not be of unit length (include/umbra/base/math/ray.h).
// Tracing the ray means finding the smallest t in that interval at which
// r(t) lies on a surface, and which surface that is.
//
// Testing every triangle costs O(n) per ray. An acceleration structure
// brings the cost to about O(log n). umbra's is a bounding volume hierarchy
// (BVH) of nested boxes. A ray that misses a box skips everything inside
// it. include/umbra/device/memory/accel_update.h explains BVHs, and how umbra
// builds, refits and rebuilds them.
//
// Embree is Intel's CPU ray tracing library. It holds geometry in scenes.
// A scene is a set of geometries of three kinds:
//
// - triangle meshes;
// - user geometries, whose primitives umbra intersects itself;
// - instances of other scenes.
//
// Committing a scene builds its BVH. A CPU device builds scenes on two
// levels:
//
// - The BLASes, in object space. Each prototype has one BLAS of its
//   triangles. Each light with a shape (sphere, rect, disk or cylinder) has
//   one BLAS of a single user primitive. That primitive's bounds and
//   intersection are the analytic ones of
//   include/umbra/render/backend/light/light_shapes.h. So a light is its exact
//   surface, not a tessellation of it.
// - The TLAS, in world space. It is one scene whose geometries are
//   instances. Each instance is a BLAS placed by an object-to-world
//   transform M. The TLAS holds one instance per instance of every
//   prototype and every shaped light. Its BVH bounds each instance's
//   world-space box. A prototype is held once, however many instances
//   place it (include/umbra/render/frontend/delegate/instancer.h explains
//   instancing).
//
// A ray descends the TLAS. At each instance it reaches, Embree carries the
// ray into the instance's object space, and descends that BLAS:
//
//   o' = M⁻¹(o)    d' = M⁻¹(d)
//
// Embree transforms d' as a vector, without translation, and does not
// normalize it. An affine map sends r(t) to r'(t) = o' + t·d' for the same
// t. So the t found in object space is the t in world space, with no
// conversion back. That is why a ray's direction need not be of unit
// length. The nearest hit so far becomes the ray's t_max, so the ray skips
// a box that lies beyond it.
//
// Packets. Neighboring pixels send their camera rays along almost the same
// way, so the rays visit almost the same boxes. Embree traces 8 such rays at
// once, as a packet, with one ray in each lane of a SIMD register. For rays
// it is told are coherent, it bounds the packet by a frustum: a pyramid with
// its tip cut off, which holds all 8 rays. One test of a box against the
// frustum then skips the box for all of them. So the camera rays are traced
// in packets. Three limits hold:
//
// - Embree traverses by frustum only the BVHs without motion blur. It
//   traverses the others ray by ray, or box by box for the whole packet.
// - The gain falls as the rays of a packet part. So a packet takes the rays
//   of a block of 4 × 2 pixels (src/device/cpu/stages.cc).
// - The rays after a bounce go every way, so they are traced one by one.
//
// Motion blur. A frame integrates over its shutter. Each ray carries a time
// τ in [0, 1], 0 when the shutter opens and 1 when it closes
// (include/umbra/render/frontend/delegate/motion.h explains the shutter and
// motion samples).
//
// - A prototype whose points move has N > 1 time steps, equally spaced
//   over [0, 1]. Each time step holds the points of one motion sample.
// - At τ, Embree takes the two time steps i and i + 1 around s, and
//   interpolates each point linearly between them:
//
//   s = τ·(N − 1)    i = ⌊s⌋    f = s − i
//   p(τ) = (1 − f)·pᵢ + f·pᵢ₊₁
//
// - An instance that moves has one transform per time step. Embree
//   interpolates the transforms linearly in the same way.
// - The BVHs of moving geometry bound it over each time segment. So a ray
//   at any τ finds it.
//
// What a hit records. Embree reports these of the nearest hit:
//
// - t (tfar);
// - the id of the instance in the TLAS (instID[0]);
// - the id of the geometry within the instanced scene (geomID), always 0
//   here, since each BLAS holds one geometry;
// - the primitive within that geometry (primID): the triangle's index, or
//   0 for a light's one primitive;
// - the geometric normal Ng, not normalized, in the space of the instanced
//   scene: an object's or a light's.
//
// The CPU device maps the instance id to a Placement, through a table
// filled as the TLAS is built. The Placement names the prototype or light,
// and which of its instances the hit met. The device carries the normal
// into world space by M's inverse transpose.
//
// Sources:
// - Ingo Wald, Sven Woop, Carsten Benthin, Gregory S. Johnson and Manfred
//   Ernst, "Embree: A Kernel Framework for Efficient CPU Ray Tracing", ACM
//   Transactions on Graphics 33(4) (SIGGRAPH 2014), 2014,
//   doi:10.1145/2601097.2601199. The kernels and their API.
// - Intel, "Embree API Reference", https://www.embree.org/api.html.
//   Instances, time steps, user geometries, ray packets and
//   RTC_RAY_QUERY_FLAG_COHERENT.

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

// Whether `ray` meets anything in the TLAS `top` between its two ends.
// `time` is when the ray is cast, within the shutter. Any hit will do, so
// this costs less than finding the nearest. Returns false when there is no
// TLAS. Never allocates or locks.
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
//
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
