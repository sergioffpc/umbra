// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The BVHs of a CPU device: the trees of boxes with which it finds quickly what
// a ray meets. A commit builds them with Embree, on the threads of the device's
// arena, so they lie in the memory of its NUMA node. A render only traces rays
// through them.
//
// The device builds three kinds. Each is a scene of Embree's, once it is
// committed:
//
//   built over                    how many             in the space of
//   a prototype's triangles       one per prototype    the object
//   one shape of a light          one per light that   the light
//                                 has a shape
//   the instances of the others   one, the TLAS        the world
//
// src/device/cpu/trace.h explains the scenes, and how a ray goes down from the
// TLAS to the others. include/umbra/device/memory/accel_update.h explains the
// trees, and when one is built, refitted or rebuilt.
//
// What moves. A mesh whose points move gives them at several times over the
// shutter, its motion samples. Its BVH then covers all of these times. An
// instance that moves gives one transform per motion sample in the same way.

#pragma once

#include <embree4/rtcore_device.h>
#include <embree4/rtcore_scene.h>

#include <cstdint>
#include <expected>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/instance.h"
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

// What a prototype's BVH is built for. A BVH that can follow points that move
// costs more to trace than one that cannot.
enum class BvhKind : std::uint8_t {
  // For tracing alone, as for geometry that stands still. Embree builds it at
  // its default quality. It is the cheapest to trace, but has to be rebuilt
  // when a point moves.
  kStatic,
  // To be refitted when its points change. A refit keeps the tree as it is, and
  // only computes the boxes again from the new points, from the bottom up.
  // Embree builds such a BVH at its refit quality, and it costs more to trace.
  kRefittable,
};

// Builds a BVH over the triangles of `prototype`, in object space, with one
// time step per motion sample of its points. The BVH reads the points and the
// triangles where they are. So they must stay there while the BVH lives, as the
// device's own copies do. A prototype with no triangles gets an empty scene. It
// fails with Embree's error.
[[nodiscard]] std::expected<Scene, base::core::Error> BuildPrototype(
    RTCDevice device, const contract::prim::Prototype& prototype, BvhKind kind);

// Refits `scene`, a kRefittable BVH of `prototype`, to the prototype's points.
// The points have new places, but there are as many of them, with as many
// motion samples, as when the BVH was built. The farther the points have moved
// since then, the more the boxes overlap, and the slower the BVH traces. It
// fails with Embree's error.
[[nodiscard]] Status RefitPrototype(RTCDevice device, const Scene& scene,
                                    const contract::prim::Prototype& prototype);

// Builds a BVH over one shape of a light, `shape`, in light space. Embree does
// not know the shape. It calls back into this module, which finds the box of
// the shape and the rays that meet it with
// include/umbra/render/backend/light/light_shapes.h. The BVH reads `shape`
// where it is. So `shape` must outlive the BVH, and stay in place. It fails
// with Embree's error.
[[nodiscard]] std::expected<Scene, base::core::Error> BuildLight(
    RTCDevice device, render::backend::light::LightShape& shape);

// What an instance of the TLAS places. When a ray meets something, Embree gives
// the number of the instance. That number is an index into a table of these
// records, which say what the ray met.
struct Placement {
  // The prototype or the light whose BVH the instance places.
  HitPrim prim;
  // Which instance of the prototype or light, by index into its instances.
  contract::prim::InstanceIndex instance;
  // A prototype's materials, and for each triangle the index of its
  // material among them. Both view the prototype's copy, which stays put
  // until the next commit rebuilds the TLAS. Both are empty for a light.
  std::span<const contract::prim::MaterialId> materials;
  std::span<const std::uint32_t> triangle_materials;
  // A light's emitter, by its index in the device's table of them
  // (include/umbra/render/backend/light/emitter.h). It is 0 for a prototype,
  // which has none.
  render::backend::light::EmitterIndex emitter;
  // How large the numbers are that place the instance's surface in the world,
  // at any time of the shutter. They bound how far rounding may put a point off
  // the surface (include/umbra/base/math/reach.h). Tlas::Add fills it in.
  base::math::Reach reach;
};

// The TLAS while it is being built: one instance of a BVH per placement. Every
// commit builds a new one. The instances are numbered from 0, in the order of
// the calls to Add.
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
