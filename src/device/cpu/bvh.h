// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The Embree BVHs of a CPU device: one per prototype, one per shaped light,
// and the TLAS that instances them. The commit builds them in the memory of
// the device's NUMA node. The hot path only traces them.
//
// A BLAS holds a prototype's triangles in object space, or a light's one
// analytic shape in light space. The TLAS instances the BLASes in world
// space. It holds one instance per placement, with one transform per motion
// sample.
// See src/device/cpu/trace.h for how a ray traces these two levels, and
// include/umbra/device/memory/accel_update.h for BVHs and when one is built,
// refitted or rebuilt.

#pragma once

#include <embree4/rtcore_device.h>
#include <embree4/rtcore_scene.h>

#include <cstdint>
#include <expected>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_shapes.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The outcome of a build, refit or commit step. It is nothing, or why the
// step failed. Embree's error is kUnavailable, or kResourceExhausted when
// Embree runs out of memory (include/umbra/base/bridge/embree/errors.h).
using Status = std::expected<void, base::core::Error>;
using ::umbra::base::bridge::embree::Scene;

// How a prototype's BVH is built. The kind trades the cost of tracing the
// BVH against the cost of updating it when its points move.
enum class BvhKind : std::uint8_t {
  // For tracing alone, as static geometry is. It uses Embree's default
  // build quality. Its tree is the cheapest to trace, but must be rebuilt
  // when a point moves.
  kStatic,
  // To be refitted when its points change, at some cost in tracing. It uses
  // Embree's refit quality. A refit keeps the tree's topology, and only
  // recomputes its boxes, bottom up, from the new points.
  kRefittable,
};

// Builds a BVH of `prototype`'s triangles, in object space, with one time
// step per motion sample of its points. The BVH reads the prototype's points
// and triangles in place. So they must stay where they are while the BVH
// lives, as the device's own copies do. A prototype with no triangles gets
// an empty scene. It fails with Embree's error.
[[nodiscard]] std::expected<Scene, base::core::Error> BuildPrototype(
    RTCDevice device, const contract::prim::Prototype& prototype, BvhKind kind);

// Refits `scene`, a kRefittable BVH of `prototype`, to the prototype's
// points. The points changed, but are as many, with as many motion samples,
// as those the BVH was built from. The tree keeps its shape, and its boxes
// grow or shrink to the new points. So it traces slower the farther the
// points moved. It fails with Embree's error.
[[nodiscard]] Status RefitPrototype(RTCDevice device, const Scene& scene,
                                    const contract::prim::Prototype& prototype);

// Builds a BVH of one user primitive, `shape`, in light space. Embree bounds
// and intersects it through the analytic functions of
// include/umbra/render/backend/light/light_shapes.h. `shape` must outlive the
// BVH and stay where it is. The BVH only reads it. It fails with Embree's
// error.
[[nodiscard]] std::expected<Scene, base::core::Error> BuildLight(
    RTCDevice device, render::backend::light::LightShape& shape);

// What a TLAS instance places. A hit's instance id indexes these records,
// to name what the ray met.
struct Placement {
  // Whether the instance places a prototype's BVH or a light's.
  HitKind kind = HitKind::kPrototype;
  // The PrototypeId or LightId, by its number.
  std::uint32_t id = 0;
  // Which instance of the prototype or light, by index into its instances.
  std::uint32_t instance = 0;
  // A prototype's materials, and for each triangle the index of its
  // material among them. Both view the prototype's copy, which stays put
  // until the next commit rebuilds the TLAS. Both are empty for a light.
  std::span<const contract::prim::MaterialId> materials;
  std::span<const std::uint32_t> triangle_materials;
  // A light's emitter, by its index in the device's table of them
  // (include/umbra/render/backend/light/emitter.h). It is 0 for a prototype,
  // which has none.
  render::backend::light::EmitterIndex emitter;
  // How large the numbers are that place the instance's surface in the
  // world, over the shutter. They bound the rounding of a point on it
  // (include/umbra/base/math/reach.h). Tlas::Add fills it in.
  base::math::Reach reach;
};

// The TLAS being built: an instance of a BVH per placement. It is built
// anew at every commit. The instance ids Embree reports follow the order of
// Add.
class Tlas {
 public:
  // Makes an empty TLAS, of Embree's `device`.
  explicit Tlas(RTCDevice device);

  // Places `bvh` with the transforms of `instance`, a prototype's or a
  // light's, one time step per motion sample. It records `placement` for the
  // instance id, with the reach of its surface. It does nothing when `bvh`
  // or the TLAS is null. An Embree failure shows at Build.
  template <typename Space>
  void Add(const Scene& bvh, const contract::prim::Placement<Space>& instance,
           const Placement& placement);

  // Builds the TLAS, and returns it with what each of its instances places,
  // by instance id. Its BVH bounds each instance's world-space box over the
  // shutter. It fails with Embree's error.
  [[nodiscard]] std::expected<std::pair<Scene, std::vector<Placement>>,
                              base::core::Error>
  Build() &&;

 private:
  // The process's Embree device, which makes every geometry.
  RTCDevice device_;
  // The scene of instances. It is null when Embree could not make it.
  Scene scene_;
  // One placement per instance attached, in order. Placement i is that of
  // instance id i.
  std::vector<Placement> placements_;
};

// Returns the box that holds every instance of `top`, a built TLAS, over the
// whole shutter. Returns the empty box for a null or empty TLAS.
[[nodiscard]] base::math::Boxf<base::math::World> WorldBoundsOf(
    RTCScene UMBRA_NULLABLE top);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
