// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPU device of a NUMA node: it runs its commits and renders on its
// arena, bound to the node, so that everything they allocate and touch lies
// in the node's memory (docs/adr/0013-devices-render-from-their-own-memory.md;
// see include/umbra/core/cpu_topology.h for NUMA). It traces rays through
// its two-level Embree BVH; see src/device/cpu/trace.h.
//
// How it works:
//
// 1. Commit applies the change set on the arena (src/device/cpu/commit.h):
//    ids, copies, BVHs and the top level. On failure it drops the top level,
//    whose instances may point to BVHs or copies the failed commit
//    replaced.
// 2. Render makes the product's camera model from the camera it holds, plans
//    the film's layout, then, on the arena, readies the film and the
//    sampler's cache and renders the tiles it takes, one batch of as many
//    tiles as the arena has threads at a time (src/device/cpu/render.h).
// 3. Intersect traces one ray through the top level of the last commit.

#include "umbra/device/cpu/cpu_device.h"

#include <embree4/rtcore_device.h>

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "arena.h"
#include "bvh.h"
#include "commit.h"
#include "copies.h"
#include "held.h"
#include "render.h"
#include "trace.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/change_set.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/id_table.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/owners.h"

namespace umbra::device::cpu {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::device::cpu::internal::Status;

// Everything a CPU device holds. Members are made in order: the arena
// takes the name, which outlives it.
struct CpuDevice::State {
  explicit State(int node)
      : name(device::DeviceName(device::DeviceKind::kCpu, node)),
        arena(node, name) {}

  // "cpu<node>".
  std::string name;
  // Its oneTBB arena, bound to the node, which runs every commit and render.
  internal::Arena arena;
  // The process's Embree device, as it was when the device was made; null
  // when Embree was not initialized, and every commit then fails.
  RTCDevice UMBRA_NULLABLE embree = ext::embree::ProcessDevice();
  // Its copies of the prims, their BVHs and the top level.
  internal::Held held;
  // Its film and sampler's cache, kept across renders.
  internal::Film film;
};

CpuDevice::CpuDevice(int node) : state_(std::make_unique<State>(node)) {}

CpuDevice::~CpuDevice() = default;

std::string_view CpuDevice::name() const { return state_->name; }

std::expected<void, Error> CpuDevice::Commit(const device::ChangeSet& changes) {
  State& state = *state_;
  RTCDevice UMBRA_NULLABLE embree = state.embree;
  if (embree == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Embree is not initialized"));
  }
  // Not null: checked above.
  RTCDevice device = embree;
  Status status;
  state.arena.Execute([&state, &changes, device, &status] {
    status = internal::Commit(state.held, changes, device, state.name);
  });
  if (!status.has_value()) {
    // The BVHs may point to copies the failed commit replaced: nothing
    // traces them until a commit succeeds.
    state.held.top = ext::embree::Scene();
    state.held.placements.clear();
  }
  return status;
}

std::expected<void, Error> CpuDevice::Render(
    const device::FrameParameters& frame, device::TileQueue& tiles) {
  State& state = *state_;
  const std::optional<device::CameraModel> camera = device::FrameCameraModel(
      state.held.cameras, frame,
      [](const internal::Copy<device::Camera>& held) { return held.view; });
  if (!camera.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal, std::format("{} holds no camera {}", state.name,
                                          std::to_underlying(frame.camera))));
  }
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (!layout.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{} renders at most {} vars, not {}", state.name,
                          device::kMaxFilmPlanes, frame.vars.size())));
  }
  Status status;
  // On the arena: the film and the sampler's cache are first touched, so
  // allocated, on the node, and the tiles render on its threads.
  state.arena.Execute([&] {
    internal::PrepareFilm(state.film, *layout, state.name);
    const internal::RenderInputs inputs{
        .device = this,
        .sampling =
            {
                .camera = &*camera,
                .sampler_cache = state.film.sampler_cache.data(),
                .samples_per_pixel = frame.samples_per_pixel,
            },
        // One tile per thread of the arena in each batch.
        .batch_size = static_cast<std::uint64_t>(state.arena.concurrency()),
    };
    status = internal::RenderBatches(
        inputs, frame, tiles, {.layout = &*layout, .film = state.film.planes});
  });
  return status;
}

std::optional<Hit> CpuDevice::Intersect(const Ray& ray) const
    [[clang::nonblocking]] {
  return internal::Intersect(state_->held.top.get(), state_->held.placements,
                             ray);
}

}  // namespace umbra::device::cpu
