// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The CPU device of a NUMA node. It holds the state of the device, and runs
// every commit and every render on the device's arena, a group of threads that
// keep to the node (src/device/cpu/arena.h). So what they allocate and touch
// lies in the node's memory
// (docs/adr/0013-devices-render-from-their-own-memory.md).
//
// How it works:
//
// 1. Commit applies the change set on the arena (src/device/cpu/commit.h). Then
//    it adds to the commit's figures the bytes that the device holds: its
//    copies, its film, its paths, and what Embree holds for it.
// 2. When a commit fails, the device drops its TLAS, the tree through which a
//    ray reaches everything else. Its instances may point to BVHs or copies
//    that the failed commit has replaced. Without it, a ray meets nothing.
// 3. When Embree runs out of memory (kResourceExhausted), the device first
//    counts what it holds, so that its figures say what filled the memory.
//    Then it drops all that it holds. It sits out the rest of the run
//    (include/umbra/device/pipeline/device.h).
// 4. When the device's own copies run out of memory, the process ends. The
//    device is built without exceptions, so a failed `new` cannot be reported
//    as an error.
// 5. Guide copies the frame's guiding field on the arena, or drops it, and
//    counts it in the commit's figures, under a kind of its own. The next
//    commit drops it.
// 6. Render renders a product (src/device/cpu/render.h).
//    a. It makes the camera model from the camera that the device holds.
//    b. It plans the layout of the film: which plane holds which render var.
//    c. On the arena, it readies the film, the tables and the paths, and copies
//       what the product gives into the device's state.
//    d. On the arena, it renders batches of passes until none is left, and
//       hands its film to the host.

#include "umbra/device/cpu/cpu_device.h"

#include <embree4/rtcore_device.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <cstddef>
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
#include "estimate.h"
#include "held.h"
#include "learning.h"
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
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/memory/frame_camera.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "zone_render.h"

namespace umbra::device::cpu {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::device::cpu::internal::Status;

namespace {

// Returns the bytes of the arrays of `field`, or none for no field.
base::quantity::Bytes FieldBytes(
    const std::optional<render::backend::guiding::FieldArrays>& field) {
  if (!field.has_value()) {
    return {};
  }
  const render::backend::guiding::GuidingField view = field->View();
  return base::quantity::BytesOf<std::byte>(
      view.nodes.size_bytes() + view.regions.size_bytes() +
      view.neighbours.size_bytes() + view.lobes.size_bytes());
}

// Returns the bytes of the lists in which the threads of `render` note the
// places of light samples that they fill in a learning render
// (internal::BounceRecords::kept).
base::quantity::Bytes KeptListBytes(const internal::RenderState& render) {
  std::size_t entries = 0;
  for (const std::unique_ptr<internal::BounceRecords>& records :
       render.records) {
    entries += records->kept.capacity();
  }
  return base::quantity::BytesOf<std::span<const contract::pass::LightSample>>(
      entries);
}

// Returns the bytes `render` holds besides what its commits gave it, by
// kind: its film and the tables it samples with, its threads' paths with
// what a learning render keeps of them, and its guiding field.
contract::metric::HeldByKind CountWorking(const internal::RenderState& render) {
  using base::quantity::BytesOf;
  using enum contract::metric::MemoryKind;
  const internal::Film& film = render.film;
  contract::metric::HeldByKind kinds;
  kinds.at(kFilms) = BytesOf<std::byte>(film.sampler_cache.capacity()) +
                     BytesOf<render::backend::spectrum::SpectralTables>(
                         film.spectral_tables == nullptr ? 0 : 1) +
                     BytesOf<float>(film.planes.capacity());
  kinds.at(kPaths) =
      BytesOf<internal::PathBuffer>(render.paths.size()) +
      BytesOf<internal::BounceRecords>(render.records.size()) +
      KeptListBytes(render) +
      BytesOf<contract::pass::LightSample>(render.learned.capacity());
  kinds.at(kGuiding) = FieldBytes(render.field);
  return kinds;
}

// Returns the bytes a device holds, by kind: what `render` holds, and what
// Embree holds for it, `structures`. Embree holds the BVHs and the TLAS.
contract::metric::HeldByKind CountDevice(const internal::RenderState& render,
                                         base::quantity::Bytes structures) {
  contract::metric::HeldByKind kinds = internal::CountHeld(render.held);
  kinds += CountWorking(render);
  kinds.at(contract::metric::MemoryKind::kStructures) += structures;
  return kinds;
}

// Sets the bytes held of `figures` to those that `render` and Embree's
// `structures` hold.
void CountInto(contract::metric::CommitFigures& figures,
               const internal::RenderState& render,
               base::quantity::Bytes structures) {
  figures.held_by_kind = CountDevice(render, structures);
  figures.held_bytes = figures.held_by_kind.total();
}

// Drops what `render` holds after a commit that failed with `error`, on the
// device's arena. Embree holds `structures` bytes for the device, before the
// drop. When the commit ran out of memory, `figures` first counts what the
// device held, to say what filled its memory
// (include/umbra/device/pipeline/device.h, last_commit).
void DropAfter(const Error& error, internal::RenderState& render,
               contract::metric::CommitFigures& figures,
               base::quantity::Bytes structures) {
  const bool out_of_memory = error.code() == ErrorCode::kResourceExhausted;
  if (out_of_memory) {
    CountInto(figures, render, structures);
  }
  // The BVHs may point to copies the failed commit replaced. Nothing traces
  // them until a commit succeeds. The arena releases the TLAS, so that
  // Embree's account counts the free.
  render.held.top = base::bridge::embree::Scene();
  render.held.placements.clear();
  if (out_of_memory) {
    // Out of memory, the device sits out the rest of the run, given nothing
    // more (include/umbra/device/pipeline/device.h). So it drops the rest of
    // what it holds too, after the TLAS.
    render.held = internal::Held();
  }
}

}  // namespace

// Everything a CPU device holds. The members are made in their order. The arena
// takes the name and the account of Embree's memory, so both are made before it
// and outlive it. The render state is made on the arena, so it lies on the
// node. The rest is made on the thread that makes the device, and no batch
// reads it.
struct CpuDevice::State {
  State(base::identity::NumaNode node,
        base::math::Vector2i<base::math::Raster> image_tile_size)
      : name(contract::metric::DeviceName(node)),
        arena(node, name, embree_memory),
        meter(node) {
    internal::MonitorEmbreeMemory(embree);
    arena.Execute([this, image_tile_size] {
      render = internal::MakeRenderState(name, image_tile_size);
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
                     base::math::Vector2i<base::math::Raster> image_tile_size)
    : state_(std::make_unique<State>(node, image_tile_size)) {}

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
    // The guiding field belongs to the frame before. Guide hands over the
    // field of this one.
    render.field.reset();
    status = internal::Commit(render.held, changes, device, state.name,
                              state.last_commit);
    if (!status.has_value()) {
      DropAfter(status.error(), render, state.last_commit,
                state.embree_memory.bytes());
    }
  });
  if (status.has_value() ||
      status.error().code() != ErrorCode::kResourceExhausted) {
    CountInto(state.last_commit, render, state.embree_memory.bytes());
  }
  return status;
}

std::expected<void, Error> CpuDevice::Guide(
    const render::backend::guiding::FieldArrays* UMBRA_NULLABLE field) {
  State& state = *state_;
  internal::RenderState& render = *state.render;
  // The arena copies the field, so its arrays lie in the node's memory.
  state.arena.Execute([&render, field] {
    if (field == nullptr) {
      render.field.reset();
    } else {
      render.field = *field;
    }
  });
  CountInto(state.last_commit, render, state.embree_memory.bytes());
  return {};
}

std::expected<pipeline::MemoryEstimate, Error> CpuDevice::EstimateMemory(
    const contract::prim::ChangeSet& changes,
    std::span<const contract::product::FrameParameters> products) {
  auto estimate = pipeline::ListPrims(changes);
  if (!estimate.has_value()) {
    return estimate;
  }
  State& state = *state_;
  // Each thread of the arena holds a buffer of paths once a product renders.
  internal::ArenaThreadCount threads;
  state.arena.Execute([&threads] {
    threads = internal::ArenaThreadCount(
        static_cast<std::uint32_t>(tbb::this_task_arena::max_concurrency()));
  });
  internal::EstimateHeld(changes, products, threads, *estimate);
  estimate->capacity = state.meter.Read().memory_total;
  return estimate;
}

contract::metric::CommitFigures CpuDevice::last_commit() const {
  return state_->last_commit;
}

base::machine::LiveFigures CpuDevice::HardwareFigures() const {
  return state_->meter.Read();
}

std::expected<render::backend::camera::CameraModel, Error> CpuDevice::CameraOf(
    const contract::product::FrameParameters& frame) const {
  const State& state = *state_;
  const std::optional<render::backend::camera::CameraModel> camera =
      memory::FrameCameraModel(
          state.render->held.cameras, frame,
          [](const internal::Copy<contract::prim::Camera>& held) {
            return held.view;
          });
  if (!camera.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInternal, std::format("{} holds no camera {}", state.name,
                                          std::to_underlying(frame.camera))));
  }
  return *camera;
}

std::expected<std::vector<contract::pass::LightSample>, Error> CpuDevice::Learn(
    const contract::product::FrameParameters& frame,
    const contract::film::PassBatch& passes, std::span<float> film) {
  State& state = *state_;
  internal::RenderState& render = *state.render;
  const auto camera = CameraOf(frame);
  if (!camera.has_value()) {
    return std::unexpected(camera.error());
  }
  const std::optional<contract::film::FilmLayout> layout =
      contract::film::PlanFilm(frame);
  if (!layout.has_value()) {
    return std::unexpected(Error(ErrorCode::kInvalidArgument,
                                 std::format("{} cannot trace a small image of "
                                             "{} vars",
                                             state.name, frame.vars.size())));
  }
  std::vector<contract::pass::LightSample> samples;
  // The arena traces, as it renders: on the node's threads, from the node's
  // memory.
  state.arena.Execute([&] {
    internal::StartProduct(render, *camera, *layout, frame, state.name);
    samples = internal::TraceToLearn(render, passes, state.name);
  });
  if (!frame.vars.empty()) {
    UMBRA_EXPECTS(film.size() >= layout->floats.Value(),
                  "the caller's film holds the device film (Device::Learn)");
    const std::span<const float> traced(render.film.planes);
    std::ranges::copy(traced.first(layout->floats.Value()), film.begin());
  }
  return samples;
}

std::expected<void, Error> CpuDevice::Render(
    const contract::product::FrameParameters& frame,
    contract::pass::ImageTileCounter& passes, contract::film::HostFilm& film,
    contract::pass::BatchLog& batches) {
  State& state = *state_;
  internal::RenderState& render = *state.render;
  const auto camera = CameraOf(frame);
  if (!camera.has_value()) {
    return std::unexpected(camera.error());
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
    status = internal::RenderZones(render, frame,
                                   {.counter = &passes, .log = &batches}, film);
  });
  return status;
}

}  // namespace umbra::device::cpu
