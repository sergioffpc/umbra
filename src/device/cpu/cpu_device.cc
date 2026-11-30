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
//    ids, copies, BVHs and the top level, and counts its figures, then adds
//    to them the bytes it holds: its copies, its film and what Embree holds
//    for it. On failure it drops the top level, on the arena too, whose
//    instances may point to BVHs or copies the failed commit replaced.
// 2. Render makes the product's camera model from the camera it holds, plans
//    the film's layout, then, on the arena, readies the film and the
//    sampler's cache and renders the batches of passes it takes, each over
//    every pixel, and hands its film to the host (src/device/cpu/render.h).
// 3. Intersect traces one ray through the top level of the last commit.

#include "umbra/device/cpu/cpu_device.h"

#include <Imath/ImathVec.h>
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
#include "embree_memory.h"
#include "held.h"
#include "render.h"
#include "trace.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/base_color.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/direct_light.h"
#include "umbra/device/film.h"
#include "umbra/device/id_table.h"
#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"
#include "umbra/ext/embree/owners.h"

namespace umbra::device::cpu {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;
using ::umbra::device::cpu::internal::Status;

namespace {

// The bytes `film` holds.
std::uint64_t FilmBytes(const internal::Film& film) {
  return film.sampler_cache.capacity() +
         (film.planes.capacity() * sizeof(float));
}

}  // namespace

// Everything a CPU device holds. Members are made in order: the arena
// takes the name and the account of Embree's memory, which outlive it.
struct CpuDevice::State {
  explicit State(int node)
      : name(device::DeviceName(device::DeviceKind::kCpu, node)),
        arena(node, name, embree_memory) {
    internal::MonitorEmbreeMemory(embree);
  }

  // "cpu<node>".
  std::string name;
  // The bytes Embree holds for the device, which the threads of its arena
  // charge to it.
  internal::EmbreeMemory embree_memory;
  // Its oneTBB arena, bound to the node, which runs every commit and render.
  internal::Arena arena;
  // The process's Embree device, as it was when the device was made; null
  // when Embree was not initialized, and every commit then fails.
  RTCDevice UMBRA_NULLABLE embree = ext::embree::ProcessDevice();
  // Its copies of the prims, their BVHs and the top level.
  internal::Held held;
  // Its film and sampler's cache, kept across renders.
  internal::Film film;
  // What its last commit did.
  device::CommitFigures last_commit;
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
    status = internal::Commit(state.held, changes, device, state.name,
                              state.last_commit);
    if (!status.has_value()) {
      // The BVHs may point to copies the failed commit replaced: nothing
      // traces them until a commit succeeds. Released on the arena, so
      // that Embree's account counts the free.
      state.held.top = ext::embree::Scene();
      state.held.placements.clear();
    }
  });
  state.last_commit.held_bytes = internal::HeldBytes(state.held) +
                                 FilmBytes(state.film) +
                                 state.embree_memory.bytes();
  return status;
}

device::CommitFigures CpuDevice::last_commit() const {
  return state_->last_commit;
}

std::expected<void, Error> CpuDevice::Render(
    const device::FrameParameters& frame, device::PassCounter& passes,
    device::HostFilm& film, device::BatchLog& batches) {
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
  // allocated, on the node, and the passes render on its threads.
  state.arena.Execute([&] {
    internal::PrepareFilm(state.film, *layout, state.name);
    const internal::RenderInputs inputs{
        .device = this,
        .camera = &*camera,
        .sampler_cache = state.film.sampler_cache.data(),
    };
    status = internal::RenderBatches(
        inputs, frame, {.counter = &passes, .log = &batches}, film,
        {.layout = &*layout, .film = state.film.planes});
  });
  return status;
}

std::optional<Hit> CpuDevice::Intersect(const Ray& ray) const
    [[clang::nonblocking]] {
  return internal::Intersect(state_->held.top.get(), state_->held.placements,
                             ray);
}

bool CpuDevice::IsOccluded(const device::ShadowRay& ray) const
    [[clang::nonblocking]] {
  return internal::IsOccluded(state_->held.top.get(), ray);
}

device::SceneLights CpuDevice::Lights() const [[clang::nonblocking]] {
  const device::LightTables& tables = state_->held.light_tables;
  return {
      .lights = tables.lights,
      .instances = tables.instances,
      .keys = tables.keys,
  };
}

Imath::V3f CpuDevice::BaseColorOf(const Hit& hit) const [[clang::nonblocking]] {
  const internal::Held& held = state_->held;
  if (hit.kind == HitKind::kLight) {
    return hit.id < held.light_colors.size()
               ? std::span(held.light_colors).subspan(hit.id, 1).front()
               : Imath::V3f(0.0F);
  }
  const auto fallback = Imath::V3f(device::kFallbackBaseColor);
  if (!hit.material.has_value()) {
    return fallback;
  }
  const auto material = std::to_underlying(*hit.material);
  return material < held.base_colors.size()
             ? std::span(held.base_colors).subspan(material, 1).front()
             : fallback;
}

}  // namespace umbra::device::cpu
