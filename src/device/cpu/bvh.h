// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The Embree BVHs of a CPU device: one per prototype, one per light with a
// shape, and the TLAS that instances them. The commit builds them in
// the device's NUMA node's memory; the hot path only traces them.
//
// A BLAS holds a prototype's triangles, or a light's one
// analytic shape, in object space; the TLAS instances them in world
// space, one instance per placement, with one transform per motion sample.
// See src/device/cpu/trace.h for how a ray traces these two levels, and
// include/umbra/device/accel_update.h for BVHs and when one is built,
// refitted or rebuilt.

#pragma once

#include <embree4/rtcore_device.h>
#include <embree4/rtcore_scene.h>

#include <cstdint>
#include <expected>
#include <span>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/owners.h"
#include "umbra/light/light_shapes.h"
#include "umbra/math/reach.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The outcome of a build, refit or commit step: nothing, or why it failed.
using Status = std::expected<void, core::Error>;
using ::umbra::ext::embree::Scene;

// How a prototype's BVH is built: the trade between the cost of tracing it
// and the cost of updating it when its points move.
enum class BvhKind : std::uint8_t {
  // For tracing alone, as static geometry is: Embree's default build
  // quality, whose tree is the cheapest to trace but must be rebuilt when a
  // point moves.
  kStatic,
  // To be refitted when its points change, at some cost in tracing: built
  // at Embree's refit quality, whose tree keeps its topology and only
  // recomputes its boxes, bottom up, from the new points.
  kRefittable,
};

// A BVH of `prototype`'s triangles, in object space, with one time step per
// motion sample of its points. It reads the prototype's points and
// triangles in place, so they must stay where they are while it lives: the
// device's own copies do. A prototype with no triangles gets an empty
// scene. Fails with kUnavailable, with Embree's error.
[[nodiscard]] std::expected<Scene, core::Error> BuildPrototype(
    RTCDevice device, const device::Prototype& prototype, BvhKind kind);

// Refits `scene`, a kRefittable BVH of `prototype`, to its points, which
// changed and are as many, with as many motion samples, as those it was
// built from: the tree keeps its shape and its boxes grow or shrink to the
// new points, so it traces slower the farther they moved. Fails with
// kUnavailable, with Embree's error.
[[nodiscard]] Status RefitPrototype(RTCDevice device, const Scene& scene,
                                    const device::Prototype& prototype);

// A BVH of one user primitive, `shape`, in the light's own space, which
// Embree bounds and intersects through the analytic functions of
// include/umbra/light/light_shapes.h. `shape` must outlive it and stay
// where it is; it only reads it. Fails with kUnavailable, with Embree's
// error.
[[nodiscard]] std::expected<Scene, core::Error> BuildLight(
    RTCDevice device, light::LightShape& shape);

// What a TLAS instance places: the record a hit's instance id indexes
// to name what the ray met.
struct Placement {
  // Whether the instance places a prototype's BVH or a light's.
  HitKind kind = HitKind::kPrototype;
  // The PrototypeId or LightId, by its number.
  std::uint32_t id = 0;
  // Which of its instances, by index into its instances.
  std::uint32_t instance = 0;
  // A prototype's materials and the index into them of each triangle's,
  // views of its copy, which stays put until the next commit rebuilds the
  // TLAS; empty for a light.
  std::span<const device::MaterialId> materials;
  std::span<const std::uint32_t> triangle_materials;
  // A light's emitter, by its index in the device's table of them
  // (include/umbra/light/emitter.h); 0 for a prototype, which has none.
  std::uint32_t emitter = 0;
  // How large the numbers are that place its surface in the world, over the
  // shutter. They bound the rounding of a point on it
  // (include/umbra/math/reach.h). Tlas::Add fills it in.
  math::Reach reach;
};

// The TLAS being built: an instance of a BVH per placement. It is
// built anew at every commit, and the instance ids Embree reports are the
// order of Add.
class Tlas {
 public:
  // An empty TLAS, of Embree's `device`.
  explicit Tlas(RTCDevice device);

  // Places `bvh` with the transforms of `instance`, a prototype's or a
  // light's, one time step per motion sample, and records `placement` for its
  // instance id, with the reach of its surface. Does nothing when `bvh` or the
  // TLAS is null; an Embree failure shows at Build.
  template <typename Space>
  void Add(const Scene& bvh, const device::Placement<Space>& instance,
           const Placement& placement);

  // The TLAS, built, and what each of its instances places, by
  // instance id. Its BVH bounds each instance's world-space box over the
  // shutter. Fails with kUnavailable, with Embree's error.
  [[nodiscard]] std::expected<std::pair<Scene, std::vector<Placement>>,
                              core::Error>
  Build() &&;

 private:
  // The device every geometry is made with, the process's.
  RTCDevice device_;
  // The scene of instances; null when Embree could not make it.
  Scene scene_;
  // One per instance attached, in order: index i is instance id i.
  std::vector<Placement> placements_;
};

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
