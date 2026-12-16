// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A CPU device: one NUMA node, whose render data is Embree's BVHs, built in
// the node's own memory (docs/adr/0004-render-devices.md,
// docs/adr/0013-devices-render-from-their-own-memory.md), and the rays and
// hits it traces them with.
//
// A ray is traced through two levels of BVH: one per prototype and per
// shaped light, in object space, and a TLAS that instances them in
// world space, with one transform per motion sample. See
// src/device/cpu/trace.h for how Embree traces a ray,
// include/umbra/device/device.h for devices and frames, and
// include/umbra/device/pass_counter.h for sample passes. A device is one
// NUMA node so that its threads read only memory attached to their node;
// see include/umbra/core/cpu_topology.h.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/render_data.h"
#include "umbra/math/ray.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu {

// A ray, r(t) = origin + t·direction for t in [t_min, t_max]. Its direction
// is a vector, not a direction: t counts its lengths, and is the same in
// every instance's object space (see include/umbra/math/ray.h and
// src/device/cpu/trace.h).
struct Ray {
  // Where it starts, in meters.
  math::Pointf<math::World> origin;
  // Where it goes; never zero.
  math::Vectorf<math::World> direction;
  // When it is cast, from 0 when the shutter opens to 1 when it closes: the
  // time at which moving instances and points are interpolated.
  float time = 0.0F;
  // The nearest and the farthest t it meets something at, both included; a
  // t_min above 0 keeps a ray that leaves a surface from meeting that
  // surface again at its origin.
  math::RayParameter<float> t_min{0.0F};
  math::RayParameter<float> t_max{__builtin_huge_valf()};
};

// What a ray meets first.
enum class HitKind : std::uint8_t {
  // A triangle of a prototype's instance: geometry, which a material shades.
  kPrototype,
  // The shape of a light's instance (sphere, rect, disk or cylinder), which
  // only emits.
  kLight,
};

// Which side of a light's shape a ray meets. The side matters to a light, which
// emits from its front only.
enum class HitSide : std::uint8_t {
  // The side a light emits from: the outside of a sphere or a cylinder, and the
  // side a rect or a disk faces. The side of a prototype, whose two sides look
  // alike.
  kFront,
  // The other side of a light.
  kBack,
};

// Where a ray first meets a prototype or a shaped light.
struct Hit {
  // Whether `id` is a PrototypeId or a LightId.
  HitKind kind = HitKind::kPrototype;
  // The id of the prototype or of the light, by its number.
  std::uint32_t id = 0;
  // Which of its instances, by index into its instances.
  std::uint32_t instance = 0;
  // Which instance of the TLAS it is, by index into the device's table of them
  // (src/device/cpu/bvh.h).
  std::uint32_t placement = 0;
  // The side the ray meets.
  HitSide side = HitSide::kFront;
  // The triangle of a prototype, by index into its triangles; 0 for a
  // light, whose shape is one primitive.
  std::uint32_t primitive = 0;
  // t, where along the ray it is: a distance in meters when the ray's
  // direction is of unit length (math::DistanceAlong).
  math::RayParameter<float> parameter{0.0F};
  // The geometric normal there, facing the ray. It is +Z until a trace fills it
  // in, since every normal has unit length.
  math::Normalf<math::World> normal =
      math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
  // The material of a prototype's triangle; none for a light, or for a
  // prototype that has no material.
  std::optional<device::MaterialId> material;
};

// The side of the square tiles a CPU device cuts a batch's data window into,
// in pixels. A tile is what one thread renders before it takes another: a
// larger one costs oneTBB fewer hand-outs, a smaller one keeps its pixels
// and the BVH nodes its rays meet nearer in the caches, and balances better
// over the threads. Tuned by measuring: BM_RenderTiles
// (benchmarks/device/cpu_device_benchmark.cc) sweeps it from 8 to 64.
inline constexpr std::int32_t kTileSize = 16;

// The CPU device of a NUMA node, "cpu<node>". Everything it does runs on
// a oneTBB arena bound to the node's cores, so that the memory it
// allocates is on the node, where its threads touch it first.
//
// At each commit, it copies into that memory every prim the change set
// gives (prototypes with their instances, lights, cameras, material
// networks and textures), applies the members an update's flags name to
// its own copy, and drops what it built from the prims removed. It builds
// one Embree BVH per prototype, with one time step per motion sample of
// its points, and one BVH per light with a shape (sphere, rect, disk and
// cylinder), of one user primitive that the light shape functions
// intersect. A TLAS, rebuilt at every commit, instances them,
// with one transform per motion sample of an instance that moves.
//
// It renders the direct light of a product: the light that goes from a light to
// a surface, and from there to the camera
// (include/umbra/integrator/direct_light.h owns the theory). It takes a few
// sample passes at a time, a batch. It cuts the image into square tiles, and
// each thread of its arena renders one tile after another, through the stages
// of src/device/cpu/stages.h. Each pixel is the mean of its samples:
//
// - the color is the light the camera ray carries, in CIE XYZ, with an alpha
//   of 1. It is black where the ray meets nothing;
// - the albedo is the base color of what the ray meets first, in ACEScg;
// - the depth is the distance to it, in meters, and +∞ where there is nothing;
// - the normal is its geometric normal in world space, facing the ray, and 0
//   where there is nothing.
//
// Each commit prepares what a render looks up by id: the base color of every
// material network (include/umbra/material/base_color.h), and the table of the
// lights that it samples (include/umbra/light/emitter.h). The film lies in the
// node's memory. It holds at most kMaxFilmPlanes vars, and grows to the largest
// product. The first render makes the sampler's cache, the spectral tables and
// one buffer of paths for each thread (src/device/cpu/paths.h).
//
// kTopology rebuilds a prototype's BVH. kPoints refits it, but rebuilds it
// when it was not built to be refitted, as at the first change of its
// points, when the number of motion samples or of points changes, and after
// kMaxRefits refits in a row, as device::PlanAccelUpdate decides. It logs,
// as the device component at trace level, what each commit built, refitted
// and rebuilt of each prim, and counts the commit's figures
// (include/umbra/device/commit_figures.h): the bytes of its copies, its
// film and the BVHs Embree holds for it, which Embree's memory monitor
// charges to the device whose arena allocates them.
class CpuDevice final : public device::Device {
 public:
  // The device of NUMA node `node`, holding nothing until its first
  // commit. It takes the process's Embree device as it is made, so
  // ext::embree::Initialize must run first, or every commit fails. Its
  // arena is bound to the node when oneTBB knows of it, and covers every
  // core otherwise, as on a machine without NUMA. Its tiles are `tile_size`
  // pixels a side, at least 1; the image is the same at any size, so only a
  // benchmark or a test has a reason to give one.
  explicit CpuDevice(int node, std::int32_t tile_size = kTileSize);
  CpuDevice(const CpuDevice&) = delete;
  CpuDevice& operator=(const CpuDevice&) = delete;
  CpuDevice(CpuDevice&&) = delete;
  CpuDevice& operator=(CpuDevice&&) = delete;
  ~CpuDevice() override;

  // "cpu<node>", cheap, fixed for the device's life.
  [[nodiscard]] std::string_view name() const override;

  // Fails with kInternal when Embree was not initialized as the device was
  // made, with kUnavailable, with Embree's error, when Embree cannot build
  // a BVH (memory runs out, say), and with kInternal when an id of
  // `changes` does not apply to what it holds (device::ApplyIds). After a
  // failure it traces nothing until a commit succeeds.
  [[nodiscard]] std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override;

  // Its last commit's figures; the bytes held are counted after a failed
  // commit too.
  [[nodiscard]] device::CommitFigures last_commit() const override;

  // Fails with kInternal when it holds no camera of `frame`'s id, and with
  // kInvalidArgument when `frame` has more vars than kMaxFilmPlanes.
  [[nodiscard]] std::expected<void, core::Error> Render(
      const device::FrameParameters& frame, device::PassCounter& passes,
      device::HostFilm& film, device::BatchLog& batches) override;

  // Its arena, its copies of the prims and its BVHs, defined in its source
  // so that this header names no Embree or oneTBB type.
  struct State;

 private:
  // Never null: made by the constructor.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::device::cpu

UMBRA_ASSUME_NONNULL_END
