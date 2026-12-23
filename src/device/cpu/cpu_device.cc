// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPU device of a NUMA node runs its commits and renders on its arena,
// bound to the node. So everything they allocate and touch lies in the
// node's memory (docs/adr/0013-devices-render-from-their-own-memory.md). See
// include/umbra/base/machine/cpu_topology.h for NUMA. The device traces rays
// through its two-level Embree BVH (src/device/cpu/trace.h).
//
// How it works:
//
// 1. Commit applies the change set on the arena (src/device/cpu/commit.h).
//    a. It applies the ids, the copies, the BVHs and the TLAS, and counts
//       the commit's figures.
//    b. It adds to the figures the bytes the device holds: its copies, its
//       film and what Embree holds for it.
//    c. On failure, it drops the TLAS, on the arena too. The TLAS's
//       instances may point to BVHs or copies that the failed commit
//       replaced.
//    d. Out of memory (kResourceExhausted, from Embree), it drops all the
//       device holds. The device is given nothing more in the run.
//    Out of memory outside Embree, in the device's own copies, is no error
//    it can return. The device is built without exceptions, so a failed
//    allocation ends the process.
// 2. Render renders a product (src/device/cpu/render.h).
//    a. It makes the product's camera model from the camera it holds.
//    b. It plans the film's layout.
//    c. On the arena, it readies the film and the sampler's cache. It copies
//       the camera model, the layout and the data window into its render
//       state.
//    d. It renders the batches of passes it takes, each over every tile of
//       the window.
//    e. It hands its film to the host.

#include "umbra/device/cpu/cpu_device.h"

#include <embree4/rtcore_device.h>

#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <optional>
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
#include "paths.h"
#include "render.h"
#include "umbra/base/bridge/embree/owners.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/node_figures.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/memory/frame_camera.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::device::cpu {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::device::cpu::internal::Status;

namespace {

// Returns the bytes `render` holds besides what its commits gave it, by
// kind: its film and the tables it samples with, then its threads' paths.
contract::metric::HeldByKind WorkingBytes(const internal::RenderState& render) {
  using base::quantity::BytesOf;
  using enum contract::metric::MemoryKind;
  const internal::Film& film = render.film;
  contract::metric::HeldByKind kinds;
  kinds.at(kFilms) = BytesOf<std::byte>(film.sampler_cache.capacity()) +
                     BytesOf<render::backend::spectrum::SpectralTables>(
                         film.spectral_tables == nullptr ? 0 : 1) +
                     BytesOf<float>(film.planes.capacity());
  kinds.at(kPaths) = BytesOf<internal::PathBuffer>(render.paths.size());
  return kinds;
}

// Returns the bytes a device holds, by kind: what `render` holds, and what
// Embree holds for it, `structures`. Embree holds the BVHs and the TLAS.
contract::metric::HeldByKind HeldByKindOf(const internal::RenderState& render,
                                          base::quantity::Bytes structures) {
  contract::metric::HeldByKind kinds = internal::HeldBytes(render.held);
  kinds += WorkingBytes(render);
  kinds.at(contract::metric::MemoryKind::kStructures) += structures;
  return kinds;
}

}  // namespace

// Everything a CPU device holds. The members are made in order. The arena
// takes the name and the account of Embree's memory, which outlive it. The
// arena then makes the render state. The rest is made on the thread that
// makes the device, and no batch reads it.
struct CpuDevice::State {
  State(base::identity::NumaNode node,
        base::math::Vector2i<base::math::Raster> tile_size)
      : name(contract::metric::DeviceName(node)),
        arena(node, name, embree_memory),
        meter(node) {
    internal::MonitorEmbreeMemory(embree);
    arena.Execute([this, tile_size] {
      render = internal::MakeRenderState(name, tile_size);
    });
  }

  // The device's name, "cpu<node>".
  std::string name;
  // The bytes Embree holds for the device. The threads of its arena charge
  // them to it.
  internal::EmbreeMemory embree_memory;
  // The device's oneTBB arena, bound to the node. It runs every commit and
  // render.
  internal::Arena arena;
  // The process's Embree device, as it was when the device was made. It is
  // null when Embree was not initialized, and every commit then fails.
  RTCDevice UMBRA_NULLABLE embree = base::bridge::embree::ProcessDevice();
  // The device's copies, BVHs and film, and the inputs of its batches, made
  // on the arena. It is never null: the constructor makes it.
  std::unique_ptr<internal::RenderState> render;
  // What its last commit did.
  contract::metric::CommitFigures last_commit;
  // Reads the node's memory and slowdown, for the live progress.
  base::machine::NodeMeter meter;
};

CpuDevice::CpuDevice(base::identity::NumaNode node,
                     base::math::Vector2i<base::math::Raster> tile_size)
    : state_(std::make_unique<State>(node, tile_size)) {}

CpuDevice::~CpuDevice() = default;

std::string_view CpuDevice::name() const { return state_->name; }

std::expected<void, Error> CpuDevice::Commit(
    const contract::prim::ChangeSet& changes) {
  State& state = *state_;
  internal::RenderState& render = *state.render;
  const RTCDevice UMBRA_NULLABLE embree = state.embree;
  if (embree == nullptr) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "Embree is not initialized"));
  }
  // Not null: checked above.
  // NOLINTNEXTLINE(misc-misplaced-const): the handle is never reseated.
  const RTCDevice device = embree;
  Status status;
  // NOLINTNEXTLINE(misc-misplaced-const): the const handle, captured.
  state.arena.Execute([&state, &render, &changes, device, &status] {
    status = internal::Commit(render.held, changes, device, state.name,
                              state.last_commit);
    if (status.has_value()) {
      return;
    }
    // The BVHs may point to copies the failed commit replaced. Nothing
    // traces them until a commit succeeds. The arena releases the TLAS, so
    // that Embree's account counts the free.
    render.held.top = base::bridge::embree::Scene();
    render.held.placements.clear();
    if (status.error().code() == ErrorCode::kResourceExhausted) {
      // Out of memory, the device sits out the rest of the run, given
      // nothing more (include/umbra/device/pipeline/device.h). So it drops the
      // rest of what it holds too, after the TLAS.
      render.held = internal::Held();
    }
  });
  state.last_commit.held_by_kind =
      HeldByKindOf(render, state.embree_memory.bytes());
  state.last_commit.held_bytes = state.last_commit.held_by_kind.total();
  return status;
}

contract::metric::CommitFigures CpuDevice::last_commit() const {
  return state_->last_commit;
}

base::machine::LiveFigures CpuDevice::HardwareFigures() const {
  return state_->meter.Read();
}

std::expected<void, Error> CpuDevice::Render(
    const contract::product::FrameParameters& frame,
    contract::pass::PassCounter& passes, contract::film::HostFilm& film,
    contract::pass::BatchLog& batches) {
  State& state = *state_;
  internal::RenderState& render = *state.render;
  const std::optional<render::backend::camera::CameraModel> camera =
      memory::FrameCameraModel(
          render.held.cameras, frame,
          [](const internal::Copy<contract::prim::Camera>& held) {
            return held.view;
          });
  if (!camera.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal, std::format("{} holds no camera {}", state.name,
                                          std::to_underlying(frame.camera))));
  }
  const std::optional<contract::film::FilmLayout> layout =
      contract::film::PlanFilm(frame);
  if (!layout.has_value()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{} renders at most {} vars, not {}", state.name,
                          contract::film::kMaxFilmPlanes, frame.vars.size())));
  }
  Status status;
  // The arena runs the render. So the film and the sampler's cache are first
  // touched, and allocated, on the node. The passes render on the node's
  // threads. They read the device's own copy of the product's camera model,
  // layout, window and frame number.
  state.arena.Execute([&] {
    internal::StartProduct(render, *camera, *layout, frame, state.name);
    status = internal::RenderBatches(
        render, frame, {.counter = &passes, .log = &batches}, film);
  });
  return status;
}

}  // namespace umbra::device::cpu
