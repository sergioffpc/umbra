// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A CPU device: one NUMA node, whose render data is Embree's BVHs, built in
// the node's own memory (docs/adr/0004-render-devices.md,
// docs/adr/0013-devices-render-from-their-own-memory.md), and the rays and
// hits it traces them with.
//
// A ray is traced through two levels of BVH: one per prototype and per
// shaped light, in object space, and a top level that instances them in
// world space, with one transform per motion sample. See
// src/device/cpu/trace.h for how Embree traces a ray, and
// include/umbra/device/device.h for devices, frames and sample passes. A device
// is one NUMA node so that its threads read only memory attached to their node;
// see include/umbra/core/cpu_topology.h.

#ifndef UMBRA_DEVICE_CPU_CPU_DEVICE_H_
#define UMBRA_DEVICE_CPU_CPU_DEVICE_H_

#include <Imath/ImathVec.h>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu {

// A ray in world space, r(t) = origin + t·direction for t in [t_min,
// t_max]. Its direction need not be of unit length: distances along it are
// in units of its direction, the same in every instance's object space.
struct Ray {
  // Where it starts, in meters, in world space.
  Imath::V3f origin{0.0F};
  // Where it goes, in world space; never zero.
  Imath::V3f direction{0.0F};
  // When it is cast, from 0 when the shutter opens to 1 when it closes: the
  // time at which moving instances and points are interpolated.
  float time = 0.0F;
  // The nearest and the farthest distances it meets something at, in units
  // of its direction, both included; a t_min above 0 keeps a ray that
  // leaves a surface from meeting that surface again at its origin.
  float t_min = 0.0F;
  float t_max = __builtin_huge_valf();
};

// What a ray meets first.
enum class HitKind : std::uint8_t {
  // A triangle of a prototype's instance: geometry, which a material shades.
  kPrototype,
  // The shape of a light's instance (sphere, rect, disk or cylinder), which
  // only emits.
  kLight,
};

// Where a ray first meets a prototype or a shaped light.
struct Hit {
  // Whether `id` is a PrototypeId or a LightId.
  HitKind kind = HitKind::kPrototype;
  // The id of the prototype or of the light, by its number.
  std::uint32_t id = 0;
  // Which of its instances, by index into its instances.
  std::uint32_t instance = 0;
  // The triangle of a prototype, by index into its triangles; 0 for a
  // light, whose shape is one primitive.
  std::uint32_t primitive = 0;
  // The distance along the ray, in units of its direction: in meters when
  // the direction is of unit length.
  float distance = 0.0F;
  // The geometric normal there, in world space, of unit length, facing the
  // ray.
  Imath::V3f normal{0.0F};
  // The material of a prototype's triangle; none for a light, or for a
  // prototype that has no material.
  std::optional<device::MaterialId> material;
};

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
// intersect. A top-level BVH, rebuilt at every commit, instances them,
// with one transform per motion sample of an instance that moves.
//
// It renders a product with a placeholder integrator: a few sample passes
// in each batch it takes, spread over every pixel across the threads of its
// arena, each sample of a pixel a primary ray, cast against its BVHs, and
// its pixels the running mean of their samples, as the single-source
// placeholder pixel and film of umbra/device/film.h give them: the
// radiance along the ray, with an alpha of 1, the direct light the first
// hit reflects, through shadow rays the device traces (IsOccluded), or what
// a light it meets emits; the base color of what it meets (BaseColorOf) as
// the albedo;
// the depth of the first hit, in meters, +∞ where there is none; and its
// geometric normal in world space, facing the ray, 0 where there is none.
// At each commit it resolves the base color of every material network it
// holds (include/umbra/device/base_color.h), so a render looks it up by id,
// and lays out the tables of what its lights emit
// (include/umbra/device/light_tables.h). Its
// film, in its node's memory, holds at most kMaxFilmPlanes vars and grows to
// the largest product it renders, and its sampler's cache is initialized at its
// first render.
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
  // core otherwise, as on a machine without NUMA.
  explicit CpuDevice(int node);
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

  // What `ray` meets first, at its time, among the prototypes and the
  // shaped lights committed; none when it meets nothing, or after a commit
  // failed. Threads may call it at once, but not while a commit runs.
  [[nodiscard]] std::optional<Hit> Intersect(const Ray& ray) const
      [[clang::nonblocking]];

  // The base color of what `hit`, which Intersect found since the last
  // commit, met, linear RGB in ACEScg: its material's, resolved at the
  // commit; the fallback material's, 18% gray, for a prototype with no
  // material; and a light's own color. Threads may call it at once, but not
  // while a commit runs.
  [[nodiscard]] Imath::V3f BaseColorOf(const Hit& hit) const
      [[clang::nonblocking]];

  // Whether `ray` meets any prototype or shaped light committed within its
  // range, at its time. Threads may call it at once, but not while a commit
  // runs.
  [[nodiscard]] bool IsOccluded(const device::ShadowRay& ray) const
      [[clang::nonblocking]];

  // The lights of the last commit, as the integrator reads them; views
  // that last until the next commit.
  [[nodiscard]] device::SceneLights Lights() const [[clang::nonblocking]];

  // Its arena, its copies of the prims and its BVHs, defined in its source
  // so that this header names no Embree or oneTBB type.
  struct State;

 private:
  // Never null: made by the constructor.
  std::unique_ptr<State> state_;
};

}  // namespace umbra::device::cpu

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_CPU_DEVICE_H_
