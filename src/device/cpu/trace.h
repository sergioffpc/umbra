// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device traces a ray: it converts it to Embree's, intersects it
// with its top level, and turns Embree's hit into a Hit, on the hot path
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns the
// theory of ray tracing on the CPU with Embree; every other file of the CPU
// device points here.
//
// A ray is the half-line r(t) = o + t·d for t in [t_min, t_max], with o its
// origin, in meters in world space, d its direction, and t a distance in
// units of |d|: d need not be of unit length. Tracing it means finding the
// smallest t in that interval at which r(t) lies on a surface, and which
// surface that is. Testing every triangle is O(n) per ray; an acceleration
// structure, a bounding volume hierarchy (BVH) of nested boxes, makes it
// about O(log n): a ray that misses a box skips everything inside it. See
// include/umbra/device/accel_update.h for BVHs and how umbra builds, refits
// and rebuilds them.
//
// Embree, Intel's CPU ray tracing library, holds geometry in scenes. A
// scene is a set of geometries (triangle meshes, user geometries whose
// primitives umbra intersects itself, and instances of other scenes);
// committing it builds its BVH. A CPU device builds two levels of them:
//
// - The bottom level, in object space: one scene per prototype, of its
//   triangles, and one per light with a shape (sphere, rect, disk or
//   cylinder), of a single user primitive whose bounds and intersection
//   are the analytic ones of include/umbra/device/light_shapes.h, so a
//   light is its exact surface, not a tessellation of it.
// - The top level, in world space: one scene whose geometries are
//   instances, each a bottom-level scene placed by an object-to-world
//   transform M, one per instance of every prototype and every shaped
//   light. Its BVH bounds each instance's world-space box. A prototype is
//   held once however many instances place it (see
//   src/delegate/instancer.h for instancing).
//
// A ray descends the top level's BVH; at an instance it reaches, Embree
// carries it into the instance's object space, o' = M⁻¹(o) and d' = M⁻¹(d)
// with d' transformed as a vector, without translation and not normalized,
// and descends that bottom-level BVH. An affine map sends r(t) to
// r'(t) = o' + t·d' for the same t, so the distance found in object space
// is the distance in world space: no conversion back, and the reason a
// ray's direction need not be of unit length. The nearest hit so far
// becomes the ray's t_max, so a box that lies beyond it is skipped.
//
// Motion blur. A frame integrates over its shutter, and each ray carries a
// time τ in [0, 1], 0 at the shutter's open and 1 at its close (see
// src/delegate/motion.h for the shutter and motion samples). A prototype
// whose points move has N > 1 time steps, the points of each motion sample,
// equally spaced over [0, 1]; at τ, Embree takes the two steps around
// s = τ·(N − 1), i = ⌊s⌋ and i + 1, and interpolates each point linearly,
// p(τ) = (1 − f)·pᵢ + f·pᵢ₊₁ with f = s − i. An instance that moves has one
// transform per time step, and Embree interpolates its matrices linearly
// in the same way. The BVHs of moving geometry bound it over each time
// segment, so a ray at any τ finds it.
//
// What a hit records. Embree reports the nearest hit's distance (tfar), the
// id of the instance in the top level (instID[0]), the id of the geometry
// within the instanced scene (geomID, always 0 here: one geometry per
// bottom-level scene), the primitive within it (primID, the triangle's
// index; always 0 for a light's one primitive), and the geometric normal Ng
// in the instance's object space, not normalized. The CPU device maps the
// instance id through a table of Placement, filled as the top level is
// built, to the prototype or light and which of its instances it is, and
// carries the normal into world space with M's inverse transpose.
//
// Sources:
// - Ingo Wald, Sven Woop, Carsten Benthin, Gregory S. Johnson and Manfred
//   Ernst, "Embree: A Kernel Framework for Efficient CPU Ray Tracing", ACM
//   Transactions on Graphics 33(4) (SIGGRAPH 2014), 2014,
//   doi:10.1145/2601097.2601199; the kernels and their API.
// - Intel, "Embree API Reference", https://www.embree.org/api.html;
//   instances, time steps and user geometries.

#ifndef UMBRA_DEVICE_CPU_TRACE_H_
#define UMBRA_DEVICE_CPU_TRACE_H_

#include <Imath/ImathVec.h>
#include <embree4/rtcore_device.h>

#include <optional>
#include <span>

#include "bvh.h"
#include "held.h"
#include "umbra/core/safety.h"
#include "umbra/device/cpu/cpu_device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What `ray` meets first in `top`, whose instances place `placements`, by
// instance id; none when it meets nothing, or when there is no top level
// (before the first commit, or after one failed). `placements` must hold an
// entry for every instance id of `top`, as TopLevel::Build returns them.
// The hit's distance is in units of the ray's direction and its normal in
// world space, of unit length, facing the ray. Never allocates or locks;
// threads may call it at once on the same top level.
[[nodiscard]] std::optional<Hit> Intersect(
    RTCScene UMBRA_NULLABLE top, std::span<const Placement> placements,
    const Ray& ray) [[clang::nonblocking]];

// The base color of what `hit` met, which Intersect found in the top level
// of `held` since its last commit, linear RGB in ACEScg: its material's,
// resolved at the commit; the fallback material's for a prototype with no
// material or an unknown one; a light's own color, and black for an
// unknown light (see include/umbra/device/base_color.h). Never allocates or
// locks.
[[nodiscard]] Imath::V3f BaseColorOf(const Held& held, const Hit& hit)
    [[clang::nonblocking]];

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_TRACE_H_
