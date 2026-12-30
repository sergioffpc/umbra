// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPU device: the part of umbra that renders with the cores of a processor.
// This header also defines the rays that a CPU device traces, and what a ray
// meets.
//
// One device per NUMA node. The cores of a large machine come in groups, and
// each group has memory of its own beside it. Such a group is a NUMA node. A
// core reads the memory of its own node faster than that of another
// (include/umbra/base/machine/cpu_topology.h). So umbra makes one CPU device
// per node. The device's threads run on the node's cores, and everything they
// read while they render lies in the node's memory
// (docs/adr/0004-render-devices.md,
// docs/adr/0013-devices-render-from-their-own-memory.md). A machine of two
// nodes has two CPU devices, cpu0 and cpu1, and each holds a copy of its own of
// everything that it renders.
//
// What the device does. It does two things, in turn:
//
// 1. Commit. The device receives the prims that changed since the last commit:
//    the meshes, lights, cameras, materials and textures. It copies them into
//    its node's memory. Over them it builds trees of boxes, with which it finds
//    quickly what a ray meets (src/device/cpu/commit.h).
// 2. Render. The device takes sample passes of an image, a few at a time. A
//    sample pass is one sample of every pixel. The device follows the paths of
//    light that give those samples, and keeps the mean of each pixel
//    (src/device/cpu/render.h).
//
// Other files hold the ideas that this one uses:
//
// - src/device/cpu/trace.h: how a ray is traced;
// - src/device/cpu/paths.h: how a thread carries many paths at once;
// - include/umbra/device/pipeline/device.h: what every device does;
// - include/umbra/contract/pass/image_tile_counter.h: sample passes, and how
// devices
//   share them.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/prim/prototype.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/field_arrays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu {

// A ray: the straight line that starts at `origin` and goes along `direction`.
// Its points are origin + t·direction, for each t in [t_min, t_max].
// `direction` may have any length, and t counts its lengths. So a hit has the
// same t in the world and in the space of any object
// (include/umbra/base/math/ray.h).
struct Ray {
  // The point the ray starts from, in meters.
  base::math::Pointf<base::math::World> origin;
  // The way the ray goes. It is never zero.
  base::math::Vectorf<base::math::World> direction;
  // When the ray is cast, within the shutter. What moves is met where it stands
  // at that time (src/device/cpu/trace.h).
  base::quantity::ShutterFraction time{0.0F};
  // The range of t in which the ray meets things, both ends included. A t_min
  // above 0 leaves out what lies too close to the origin.
  base::math::RayParameter<float> t_min{0.0F};
  base::math::RayParameter<float> t_max{__builtin_huge_valf()};
};

// What a ray meets first: a triangle of a prototype, or the shape of a light
// (sphere, rect, disk or cylinder). A prototype is geometry that the device
// holds once, however often the scene shows it
// (include/umbra/render/frontend/delegate/instancer.h). It sends light on, as
// its material says. A light's shape only emits.
using HitPrim =
    std::variant<contract::prim::PrototypeId, contract::prim::LightId>;

// Which side of a light's shape a ray meets. The side matters to a light,
// which emits from its front only.
enum class HitSide : std::uint8_t {
  // The side a light emits from: the outside of a sphere or a cylinder, and
  // the side a rect or a disk faces. A prototype's hit is always on this
  // side, since its two sides look alike.
  kFront,
  // The other side of a light.
  kBack,
};

// Is the tag of the instances of a CPU device's TLAS, the tree over everything
// that the device places in the world (src/device/cpu/trace.h). The instances
// are numbered in the order in which the device placed them, and Embree names
// the one that a ray meets by that number.
struct TlasInstanceTag {
  using Rep = std::uint32_t;
};

// An instance's position in the device's TLAS.
using TlasIndex = base::quantity::Index<TlasInstanceTag>;

// Where a ray first meets a prototype or a shaped light.
struct Hit {
  // The prototype or the light the ray meets.
  HitPrim prim;
  // Which instance of the TLAS the ray meets. It is an index into the device's
  // table of placements, which says which prototype or light the instance
  // places (Placement in src/device/cpu/bvh.h).
  TlasIndex placement;
  // The side the ray meets. A prototype's is always kFront.
  HitSide side = HitSide::kFront;
  // The triangle of a prototype, by index into its triangles. It is 0 for
  // a light, whose shape is one primitive.
  contract::prim::TriangleIndex primitive;
  // The t of the hit along the ray. It is a distance in meters when the
  // ray's direction has unit length (base::math::DistanceAlong).
  base::math::RayParameter<float> parameter{0.0F};
  // The geometric normal at the hit, which stands at a right angle to the
  // surface, turned to face the ray. Every normal has unit length, so it is +Z
  // until a trace fills it in.
  base::math::Normalf<base::math::World> normal =
      base::math::Normalf<base::math::World>::Along({0.0F, 0.0F, 1.0F});
  // The material of a prototype's triangle. A light has none, and so does
  // a prototype that has no material.
  std::optional<contract::prim::MaterialId> material;
};

// The CPU device of a NUMA node, named "cpu<node>". Its threads run on the
// node's cores, and the memory that they allocate lies on the node
// (src/device/cpu/arena.h).
//
// Commit. The device brings what it holds up to date with the change set, the
// list of the prims added, updated and removed:
// 1. It drops what it holds of the prims removed.
// 2. It copies into the node's memory the prims added, and the parts that
//    changed of the prims updated.
// 3. It builds a tree of boxes, a BVH, over the triangles of each new
//    prototype, and one for each new light that has a shape. For a prototype
//    that changed, it keeps the BVH, refits it (resizes its boxes) or builds it
//    anew (include/umbra/device/memory/accel_update.h).
// 4. It builds the TLAS, the tree over every instance of these, anew.
// 5. It prepares the tables that a render looks up: the base color of each
//    material (include/umbra/render/backend/material/base_color.h), and the
//    lights that a path may choose from
//    (include/umbra/render/backend/light/emitter.h).
//
// Render. The device takes a batch of sample passes, renders it, and takes
// another until none is left. It cuts the image into image tiles, numbers them
// in the frame's image tile order
// (include/umbra/contract/product/image_tiles.h), and each of its threads
// renders one image tile after another. For each sample, a thread follows one
// path of light, which starts at the camera and goes from surface to surface
// (include/umbra/render/backend/integrator/indirect_light.h). Each pixel is the
// mean of its samples. A sample gives these:
// - the color is the light that the path finds, in CIE XYZ, with an alpha of 1;
// - the albedo is the base color of the first thing that the camera ray meets,
//   in ACEScg;
// - the depth is the distance to that first thing, in meters, and +∞ where
//   there is none;
// - the normal is that of the first thing, in world space, facing the ray, and
//   0 where there is none.
//
// Guiding. Between the commit and the first product of a frame, the device may
// get the frame's guiding field (Guide). It copies the field into the node's
// memory, and each bounce then draws its direction from the material and the
// field together (include/umbra/render/backend/integrator/guided_bsdf.h).
// Without a field, the device draws the same random numbers, and renders the
// same image, as a device that knows nothing of guiding.
//
// Memory. The first render makes the tables of the random numbers and of the
// spectra, and one buffer of paths per thread (src/device/cpu/paths.h). The
// device film, where the means are kept, holds at most kMaxFilmPlanes vars, and
// grows to the largest product rendered.
//
// Figures. The device counts what each commit copied, built and holds, and how
// long it took (include/umbra/contract/metric/commit_figures.h). It logs what
// it did to the BVH of each prim, as the device component, at trace level.
class CpuDevice final : public pipeline::Device {
 public:
  // Makes the device of NUMA node `node`. It holds nothing until its first
  // commit.
  //
  // base::bridge::embree::Initialize must run before. The device takes the
  // process's Embree device as it is made, and without one every commit fails.
  // The device's threads keep to the node's cores when oneTBB, umbra's thread
  // pool, knows of the node. Otherwise they may run on every core, as on a
  // machine without NUMA.
  //
  // Its image tiles are `image_tile_size` pixels across and down, at least 1
  // each way. The image is the same at any size, up to rounding, so only a
  // benchmark or a test has a reason to give one.
  explicit CpuDevice(base::identity::NumaNode node,
                     base::math::Vector2i<base::math::Raster> image_tile_size =
                         contract::product::kImageTileSize);
  CpuDevice(const CpuDevice&) = delete;
  CpuDevice& operator=(const CpuDevice&) = delete;
  CpuDevice(CpuDevice&&) = delete;
  CpuDevice& operator=(CpuDevice&&) = delete;
  ~CpuDevice() override;

  // Returns "cpu<node>". It is cheap, and fixed for the device's life.
  [[nodiscard]] std::string_view name() const override;

  // Applies `changes`. It fails:
  // - With kInternal, when Embree was not initialized as the device was
  //   made;
  // - With Embree's error, when Embree cannot build a BVH. The code is
  //   kResourceExhausted when memory runs out, and kUnavailable otherwise;
  // - With kInternal, when an id of `changes` does not apply to what the
  //   device holds (memory::ApplyIds).
  //
  // After a failure the device traces nothing until a commit succeeds.
  [[nodiscard]] std::expected<void, base::core::Error> Commit(
      const contract::prim::ChangeSet& changes) override;

  // Copies `field`, the guiding field of the frame committed last, into the
  // node's memory, or drops the field the device holds when `field` is null.
  // The bounces of the frame's products follow it
  // (include/umbra/render/backend/integrator/guided_bsdf.h). The next commit
  // drops it. The last commit's figures count its bytes from then on, under
  // MemoryKind::kGuiding. It does not fail: a CPU device that runs out of
  // memory ends the process.
  [[nodiscard]] std::expected<void, base::core::Error> Guide(
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE
          field) override;

  // Traces `passes` of the small image of a learning phase that `frame`
  // describes, on the node's threads, and returns the light samples of the
  // paths' bounces (src/device/cpu/learning.h). It copies its device film
  // into `film` when `frame` has vars. It fails with kInternal when the
  // device holds no camera of `frame`'s id.
  [[nodiscard]] std::expected<std::vector<contract::pass::LightSample>,
                              base::core::Error>
  Learn(const contract::product::FrameParameters& frame,
        const contract::film::PassBatch& passes,
        std::span<float> film) override;

  // Estimates what the device would hold once it had committed `changes`
  // and rendered `products`, from `changes` alone
  // (src/device/cpu/estimate.h). The copies, the tables, the film and the
  // paths are known to the byte. The lists that a commit grows, and Embree's
  // BVHs, are ranges. The capacity is the NUMA node's memory, when the
  // machine says it. Fails with kInvalidArgument as
  // pipeline::ListPrims does.
  [[nodiscard]] std::expected<pipeline::MemoryEstimate, base::core::Error>
  EstimateMemory(
      const contract::prim::ChangeSet& changes,
      std::span<const contract::product::FrameParameters> products) override;

  // Returns the last commit's figures. The bytes held are counted after a
  // failed commit too.
  [[nodiscard]] contract::metric::CommitFigures last_commit() const override;

  // Renders `frame`, and returns when `passes` has no pass left. It fails:
  // - with kInternal, when the device holds no camera of `frame`'s id;
  // - with kInvalidArgument, when `frame` has more vars than kMaxFilmPlanes;
  // - with the error of a hand-over of its film that failed.
  [[nodiscard]] std::expected<void, base::core::Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
      contract::pass::BatchLog& batches) override;

  // The device's arena, its copies of the prims and its BVHs. The source
  // defines it, so that this header names no Embree or oneTBB type.
  struct State;

 protected:
  // The NUMA node's memory, and "thermal" when its cores slowed down from
  // heat since the last read (include/umbra/base/machine/node_figures.h).
  [[nodiscard]] base::machine::LiveFigures HardwareFigures() const override;

 private:
  // The camera model of `frame`'s camera, from the device's copy of the
  // camera. Fails with kInternal when the device holds no such camera.
  [[nodiscard]] std::expected<render::backend::camera::CameraModel,
                              base::core::Error>
  CameraOf(const contract::product::FrameParameters& frame) const;

  // The device's state. It is never null: the constructor makes it.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::device::cpu

UMBRA_ASSUME_NONNULL_END
