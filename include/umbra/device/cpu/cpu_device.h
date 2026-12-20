// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A CPU device is one NUMA node. Its render data is Embree's BVHs, built in
// the node's own memory (docs/adr/0004-render-devices.md,
// docs/adr/0013-devices-render-from-their-own-memory.md). This header also
// defines the rays it traces and the hits they return.
//
// A ray is traced through two levels of BVH. The lower level holds one BVH
// per prototype and per shaped light, in object space. The TLAS instances
// them in world space, with one transform per motion sample. A device is one
// NUMA node so that its threads read only memory attached to their node.
//
// See src/device/cpu/trace.h for how Embree traces a ray,
// include/umbra/device/pipeline/device.h for devices and frames,
// include/umbra/contract/pass/pass_counter.h for sample passes, and
// include/umbra/base/machine/cpu_topology.h for NUMA.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>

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
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu {

// A ray is the set of points r(t) = origin + t·direction, for t in
// [t_min, t_max]. Its direction is a vector, not a direction: t counts its
// lengths. So t is the same in every instance's object space (see
// include/umbra/base/math/ray.h and src/device/cpu/trace.h).
struct Ray {
  // The point the ray starts from, in meters.
  base::math::Pointf<base::math::World> origin;
  // The way the ray goes. It is never zero.
  base::math::Vectorf<base::math::World> direction;
  // The time the ray is cast, within the shutter. Moving instances and
  // points are interpolated at this time.
  base::quantity::ShutterFraction time{0.0F};
  // The nearest and the farthest t the ray meets something at, both
  // included. A t_min above 0 keeps a ray that leaves a surface from meeting
  // that surface again at its origin.
  base::math::RayParameter<float> t_min{0.0F};
  base::math::RayParameter<float> t_max{__builtin_huge_valf()};
};

// What a ray meets first.
enum class HitKind : std::uint8_t {
  // A triangle of a prototype's instance. It is geometry, which a material
  // shades.
  kPrototype,
  // The shape of a light's instance (sphere, rect, disk or cylinder), which
  // only emits.
  kLight,
};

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

// Is the tag of the instances of a CPU device's TLAS, in the order the
// device placed them (src/device/cpu/bvh.h). Embree names the instance a ray
// meets by this order.
struct TlasInstanceTag {
  using Rep = std::uint32_t;
};

// An instance's position in the device's TLAS.
using TlasIndex = base::quantity::Index<TlasInstanceTag>;

// Where a ray first meets a prototype or a shaped light.
struct Hit {
  // Whether `id` is a PrototypeId or a LightId.
  HitKind kind = HitKind::kPrototype;
  // The id of the prototype or of the light, by its number.
  std::uint32_t id = 0;
  // Which instance of the prototype or light, by index into its instances.
  std::uint32_t instance = 0;
  // Which instance of the TLAS the ray meets, by index into the device's
  // table of them (src/device/cpu/bvh.h).
  TlasIndex placement;
  // The side the ray meets. A prototype's is always kFront.
  HitSide side = HitSide::kFront;
  // The triangle of a prototype, by index into its triangles. It is 0 for
  // a light, whose shape is one primitive.
  std::uint32_t primitive = 0;
  // The t of the hit along the ray. It is a distance in meters when the
  // ray's direction has unit length (base::math::DistanceAlong).
  base::math::RayParameter<float> parameter{0.0F};
  // The geometric normal at the hit, facing the ray. It is +Z until a trace
  // fills it in, since every normal has unit length.
  base::math::Normalf<base::math::World> normal =
      base::math::Normalf<base::math::World>::Along({0.0F, 0.0F, 1.0F});
  // The material of a prototype's triangle. A light has none, and so does
  // a prototype that has no material.
  std::optional<contract::prim::MaterialId> material;
};

// The size of a tile, in pixels across and down. A CPU device cuts a batch's
// data window into tiles of this size. A tile is what one thread renders
// before it takes another.
//
// - A larger tile costs oneTBB fewer hand-outs.
// - A smaller tile keeps its pixels, and the BVH nodes its rays meet, nearer
//   in the caches. It also balances better over the threads.
//
// The value is measured: BM_RenderTiles
// (benchmarks/device/cpu/cpu_device_benchmark.cc) sweeps it from 8 to 64.
inline constexpr base::math::Vector2i<base::math::Raster> kTileSize(16, 16);

// The CPU device of a NUMA node, named "cpu<node>". Everything it does runs
// on a oneTBB arena bound to the node's cores. So the memory it allocates
// lies on the node, where its threads touch it first.
//
// Commit. At each commit, the device does three things:
//
// - It copies into the node's memory every prim the change set gives:
//   prototypes with their instances, lights, cameras, material networks and
//   textures;
// - It applies to its own copy the members that an update's flags name;
// - It drops what it built from the prims removed.
//
// Then it builds one Embree BVH per prototype, with one time step per
// motion sample of its points. It builds one BVH per shaped light: a
// sphere, rect, disk or cylinder. That BVH holds one user primitive, which
// the light shape functions intersect. A TLAS, rebuilt at every commit,
// instances these BVHs. An instance that moves has one transform per motion
// sample.
//
// Render. The device renders the direct light of a product. Direct light
// goes from a light to a surface, and from there to the camera
// (include/umbra/render/backend/integrator/direct_light.h owns the theory). The
// device takes a few sample passes at a time: a batch. It cuts the image into
// square tiles. Each thread of its arena renders one tile after another,
// through the wavefront stages of src/device/cpu/stages.h. Each pixel is the
// mean of its samples:
//
// - The color is the light the camera ray carries, in CIE XYZ, with an
//   alpha of 1. It is black where the ray meets nothing.
// - The albedo is the base color of what the ray meets first, in ACEScg.
// - The depth is the distance to that hit, in meters. It is +∞ where there
//   is nothing.
// - The normal is the hit's geometric normal in world space, facing the
//   ray. It is 0 where there is nothing.
//
// Each commit prepares what a render looks up by id. It holds the base color
// of every material network
// (include/umbra/render/backend/material/base_color.h). It holds the table of
// the lights the render samples (include/umbra/render/backend/light/emitter.h).
// The film lies in the node's memory. It holds at most kMaxFilmPlanes vars, and
// grows to the largest product. The first render makes the sampler's cache and
// the spectral tables. It also makes one buffer of paths for each thread
// (src/device/cpu/paths.h).
//
// Updates. kTopology rebuilds a prototype's BVH. kPoints refits it.
// memory::PlanAccelUpdate decides to rebuild instead in three cases:
//
// - The BVH was not built to be refitted, as at the first change of its
//   points;
// - The number of motion samples or of points changes;
// - The BVH was refitted kMaxRefits times in a row.
//
// Figures. The device logs what each commit built, refitted and rebuilt of
// each prim. It logs as the device component, at trace level. It counts
// the commit's figures (include/umbra/contract/metric/commit_figures.h): the
// bytes of its copies, of its film and of the BVHs Embree holds for it.
// Embree's memory monitor charges those BVHs to the device whose arena
// allocates them.
class CpuDevice final : public pipeline::Device {
 public:
  // Makes the device of NUMA node `node`. It holds nothing until its first
  // commit.
  //
  // The device takes the process's Embree device as it is made. So
  // base::bridge::embree::Initialize must run first, or every commit fails. Its
  // arena is bound to the node when oneTBB knows of the node. Otherwise the
  // arena covers every core, as on a machine without NUMA. Its tiles are
  // `tile_size` pixels across and down, at least 1 each way. The image is the
  // same at any size, so only a benchmark or a test has a reason to give
  // one.
  explicit CpuDevice(
      base::identity::NumaNode node,
      base::math::Vector2i<base::math::Raster> tile_size = kTileSize);
  CpuDevice(const CpuDevice&) = delete;
  CpuDevice& operator=(const CpuDevice&) = delete;
  CpuDevice(CpuDevice&&) = delete;
  CpuDevice& operator=(CpuDevice&&) = delete;
  ~CpuDevice() override;

  // Returns "cpu<node>". It is cheap, and fixed for the device's life.
  [[nodiscard]] std::string_view name() const override;

  // Applies `changes`. It fails:
  //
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

  // Returns the last commit's figures. The bytes held are counted after a
  // failed commit too.
  [[nodiscard]] contract::metric::CommitFigures last_commit() const override;

  // Renders `frame`. It fails with kInternal when the device holds no camera
  // of `frame`'s id. It fails with kInvalidArgument when `frame` has more
  // vars than kMaxFilmPlanes.
  [[nodiscard]] std::expected<void, base::core::Error> Render(
      const contract::product::FrameParameters& frame,
      contract::pass::PassCounter& passes, contract::film::HostFilm& film,
      contract::pass::BatchLog& batches) override;

  // The device's arena, its copies of the prims and its BVHs. The source
  // defines it, so that this header names no Embree or oneTBB type.
  struct State;

 protected:
  // The NUMA node's memory, and "thermal" when its cores slowed down from
  // heat since the last read (include/umbra/base/machine/node_figures.h).
  [[nodiscard]] base::machine::LiveFigures HardwareFigures() const override;

 private:
  // The device's state. It is never null: the constructor makes it.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::device::cpu

UMBRA_ASSUME_NONNULL_END
