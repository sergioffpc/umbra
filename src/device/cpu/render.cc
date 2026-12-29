// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device readies the render of a product, and renders the passes of a
// learning render. src/device/cpu/render.h explains image tiles.
// src/device/cpu/stages.h says what a thread does within an image tile.
//
// How the device renders:
//
// 1. MakeRenderState allocates the state that every render reads. It runs on
// the
//    device's arena, so the state lies on the device's NUMA node
//    (src/device/cpu/arena.h).
// 2. StartProduct readies a product, on the arena too:
//    a. It makes the sampler's cache and the spectral tables, at the first
//       render.
//    b. It allocates a new device film, when the product needs more floats than
//       the one there.
//    c. It makes one buffer of paths per thread of the arena, at the first
//       render. So an image tile allocates nothing.
//    d. It copies the product's camera model, film layout, window and frame
//       number into the inputs that the image tiles read, with the view of the
//       frame's guiding field.
//    e. It numbers the window's image tiles in the product's image tile order
//       (include/umbra/contract/product/image_tiles.h). The calling thread
//       writes them, so they lie on the device's node.
//    It logs on which node each thing that it allocates lies.
// 3. RenderZones renders the product's zones, each image tile through all
//    the passes of its zone (src/device/cpu/zone_render.h).
// 4. TraceToLearn renders the passes of a learning render over the whole
//    image. oneTBB hands the image tiles of the window out to the threads of
//    the arena, in runs of consecutive numbers. A thread that has none left
//    takes some of another's, which is called stealing. Each thread renders
//    its image tiles in its own buffer of paths, which it finds by its index
//    in the arena.

#include "render.h"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "learning.h"
#include "paths.h"
#include "stages.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/machine/memory_policy.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/light_samples.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::device::cpu::internal {
namespace {

// A run of a product's image tiles: consecutive numbers in its image tile
// order.
using ImageTileRun = tbb::blocked_range<std::size_t>;

// Renders the batch's samples of `image_tiles`, one after another, in their
// order. It renders into `film`, the planes of `state`'s device film. `paths`
// is the calling thread's path buffer.
void RenderImageTiles(
    const RenderState& state, PathBuffer& paths, std::span<float> film,
    std::span<const contract::product::PixelWindow> image_tiles)
    [[clang::nonblocking]] {
  for (const contract::product::PixelWindow& image_tile : image_tiles) {
    RenderImageTile(state, paths,
                    {
                        .image_tile = image_tile,
                        .passes = state.inputs.passes,
                        .counts = state.inputs.counts,
                    },
                    film);
  }
}

// Logs the NUMA node of `what`, at debug level. `device` allocated and
// touched `what` at `address`.
void LogNode(std::string_view device, std::string_view what,
             const void* const address) {
  if (!base::diagnostic::IsLogEnabled(base::diagnostic::LogComponent::kDevice,
                                      base::diagnostic::LogLevel::kDebug)) {
    return;
  }
  const auto node = base::machine::NodeOfPage(address);
  UMBRA_LOG_DEBUG(kDevice, "{}: {} on NUMA node {}", device, what,
                  node.has_value()
                      ? std::format("{}", *node)
                      : std::format("unknown ({})", node.error().message()));
}

// Readies `film` to hold a device film of `layout`: the sampler's cache and the
// spectral tables, the first time, and planes that are large enough. The
// calling thread touches each first, so each lies on the thread's node. Logs
// where, as the device `name`.
void PrepareFilm(Film& film, const contract::film::FilmLayout& layout,
                 std::string_view name) {
  if (film.sampler_cache.empty()) {
    film.sampler_cache.resize(render::backend::sampler::kSamplerCacheSize);
    render::backend::sampler::InitializeSamplerCache(film.sampler_cache);
    LogNode(name, "sampler cache", film.sampler_cache.data());
  }
  if (film.spectral_tables == nullptr) {
    film.spectral_tables =
        std::make_unique<render::backend::spectrum::SpectralTables>();
    render::backend::spectrum::InitializeSpectralTables(*film.spectral_tables);
    LogNode(name, "spectral tables", film.spectral_tables.get());
  }
  if (film.planes.size() < layout.floats.Value()) {
    film.planes =
        std::vector<float>(static_cast<std::size_t>(layout.floats.Value()));
    LogNode(name, "film", film.planes.data());
  }
}

// Makes one buffer of paths per thread of the calling thread's arena, the first
// time. The calling thread writes zeros into all of them, and so touches every
// page first. Its memory is bound to the device's NUMA node, as that of every
// thread of the arena is, so all the buffers lie there. Logs where the first
// one lies, as the device `name`.
void PreparePaths(RenderState& state, std::string_view name) {
  const auto threads =
      static_cast<std::size_t>(tbb::this_task_arena::max_concurrency());
  if (state.paths.size() >= threads) {
    return;
  }
  state.paths.reserve(threads);
  while (state.paths.size() < threads) {
    state.paths.push_back(std::make_unique<PathBuffer>());
  }
  LogNode(name, "paths", state.paths.front().get());
}

// Makes one buffer of bounce records per thread of the calling thread's
// arena, the first time, as PreparePaths makes the buffers of paths.
void PrepareRecords(RenderState& state, std::string_view name) {
  const auto threads =
      static_cast<std::size_t>(tbb::this_task_arena::max_concurrency());
  if (state.records.size() >= threads) {
    return;
  }
  state.records.reserve(threads);
  while (state.records.size() < threads) {
    state.records.push_back(std::make_unique<BounceRecords>());
  }
  LogNode(name, "bounce records", state.records.front().get());
}

// Makes the light samples of `state` hold at least `room` samples, the first
// time and when a learning render needs more than the one before. So a round
// of a learning phase allocates the buffer once, and its units none.
void PrepareLearned(RenderState& state, std::size_t room,
                    std::string_view name) {
  if (state.learned.size() >= room) {
    return;
  }
  state.learned = std::vector<contract::pass::LightSample>(room);
  LogNode(name, "light samples", state.learned.data());
}

// Whether the paths of a render keep records of their bounces.
enum class Records : std::uint8_t {
  // The render of an image: they keep none.
  kWithout,
  // A learning render: they keep them in their thread's records.
  kWith,
};

// Points the path buffer of each thread of `state` at the thread's bounce
// records, or at none, as `records` says.
void LinkRecords(RenderState& state, Records records) {
  for (std::size_t thread = 0; thread < state.paths.size(); ++thread) {
    state.paths.at(thread)->records =
        records == Records::kWith ? state.records.at(thread).get() : nullptr;
  }
}

// Renders the batch that `state`'s inputs hold: oneTBB hands the product's
// image tiles to the threads of the arena, in runs of consecutive numbers. In
// a learning render, each thread records its bounces in the records its path
// buffer points at.
void RenderBatch(RenderState& state) {
  const RenderState& read = state;
  const std::span<float> film(state.film.planes);
  const std::span<const contract::product::PixelWindow> image_tiles(
      state.inputs.image_tiles);
  // The threads ask oneTBB for their index and their run here, outside the
  // code marked nonblocking, since oneTBB's functions have no such mark.
  // RenderImageTiles is nonblocking, and all the rendering is in it.
  tbb::parallel_for(ImageTileRun(0, image_tiles.size()),
                    [&read, film, image_tiles](const ImageTileRun& run) {
                      RenderImageTiles(
                          read, PathsOfThisThread(read), film,
                          image_tiles.subspan(run.begin(), run.size()));
                    });
}

}  // namespace

PathBuffer& PathsOfThisThread(const RenderState& state UMBRA_LIFETIMEBOUND) {
  const auto index =
      static_cast<std::size_t>(tbb::this_task_arena::current_thread_index());
  return *state.paths.at(index);
}

std::uint64_t TakeDropped(const RenderState& state) {
  std::uint64_t dropped = 0;
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    dropped += std::exchange(paths->dropped, 0);
  }
  return dropped;
}

contract::pass::RayCounts TakeRays(const RenderState& state) {
  contract::pass::RayCounts rays;
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    rays += std::exchange(paths->traced, contract::pass::RayCounts());
  }
  return rays;
}

std::unique_ptr<RenderState> MakeRenderState(
    std::string_view name,
    base::math::Vector2i<base::math::Raster> image_tile_size) {
  UMBRA_ASSERT(
      image_tile_size.x() > 0 && image_tile_size.y() > 0,
      "a device's image tile size is kImageTileSize, or one its maker chose, "
      "which CpuDevice requires to be at least 1");
  auto state = std::make_unique<RenderState>();
  state->image_tile_size = image_tile_size;
  // The first zone holds an image tile for each thread of the arena.
  state->zone_size = contract::pass::ZoneSize(
      base::quantity::ImageTileCount(
          static_cast<std::uint32_t>(tbb::this_task_arena::max_concurrency())),
      base::quantity::PixelCount(
          static_cast<std::uint64_t>(image_tile_size.x()) *
          static_cast<std::uint64_t>(image_tile_size.y())));
  LogNode(name, "render state", state.get());
  return state;
}

void StartProduct(RenderState& state,
                  const render::backend::camera::CameraModel& camera,
                  const contract::film::FilmLayout& layout,
                  const contract::product::FrameParameters& frame,
                  std::string_view name) {
  PrepareFilm(state.film, layout, name);
  PreparePaths(state, name);
  state.inputs.camera = camera;
  state.inputs.layout = layout;
  state.inputs.window = frame.image.window;
  state.inputs.frame = frame.number;
  state.inputs.field =
      state.field.has_value()
          ? std::optional<render::backend::guiding::GuidingField>(
                state.field->View())
          : std::nullopt;
  state.inputs.shown_field =
      contract::film::HasPlaneOf(layout, contract::product::VarSource::kGuiding)
          ? state.inputs.field
          : std::nullopt;
  state.inputs.image_tiles = contract::product::NumberImageTiles(
      frame.image.window, state.image_tile_size, frame.image_tile_order);
}

std::vector<contract::pass::LightSample> TraceToLearn(
    RenderState& state, const contract::film::PassBatch& passes,
    std::string_view name) {
  PrepareRecords(state, name);
  const contract::product::PixelWindow& window = state.inputs.window;
  const auto room = static_cast<std::size_t>(
      render::backend::integrator::LightSampleRoom(
          base::quantity::SampleTotal(
              static_cast<std::uint64_t>(std::max(window.width(), 0)) *
              static_cast<std::uint64_t>(std::max(window.height(), 0)) *
              passes.size().Value()))
          .Value());
  PrepareLearned(state, room, name);
  LearningOutput output{.samples = std::span(state.learned).first(room)};
  state.inputs.learning = &output;
  LinkRecords(state, Records::kWith);
  state.inputs.passes = passes;
  state.inputs.counts = {
      .before = base::quantity::SampleCount(0),
      .batch = base::quantity::SamplesIn(passes.size()),
  };
  RenderBatch(state);
  LinkRecords(state, Records::kWithout);
  state.inputs.learning = nullptr;
  std::ignore = TakeDropped(state);
  std::ignore = TakeRays(state);
  const std::span<const contract::pass::LightSample> kept =
      std::span(state.learned).first(output.taken.load());
  return {kept.begin(), kept.end()};
}

}  // namespace umbra::device::cpu::internal
