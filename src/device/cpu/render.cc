// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders the sample passes of a product, one batch after
// another. src/device/cpu/render.h explains batches and image tiles.
// src/device/cpu/stages.h says what a thread does within an image tile.
//
// How the device renders:
//
// 1. MakeRenderState allocates the state that every batch reads. It runs on the
//    device's arena, so the state lies on the device's NUMA node
//    (src/device/cpu/arena.h).
// 2. StartProduct readies a product, on the arena too:
//    a. It makes the sampler's cache and the spectral tables, at the first
//       render.
//    b. It allocates a new device film, when the product needs more floats than
//       the one there.
//    c. It makes one buffer of paths per thread of the arena, at the first
//       render. So a batch allocates nothing.
//    d. It copies the product's camera model, film layout, window and frame
//       number into the inputs that the image tiles read, with the view of the
//       frame's guiding field.
//    It logs on which node each thing that it allocates lies.
// 3. RenderBatches takes batches from the counter. Each should last about
//    contract::pass::kBatchTarget (include/umbra/contract/pass/batch_size.h).
//    It writes the passes of the batch into the inputs.
// 4. oneTBB hands the image tiles of the window out to the threads of the
//    arena. A thread gets a rectangle of image tiles that lie side by side. A
//    thread that has none left takes some of another's, which is called
//    stealing.
// 5. Each thread renders its image tiles in its own buffer of paths, which it
//    finds by its index in the arena.
// 6. Between batches, contract::film::FilmHandOff decides whether the device
//    film goes to the host's film, with the ranges of the passes that it holds.
//    It does at these times:
//    a. after the batch that follows a copy request;
//    b. on a render node, before the device waits for passes;
//    c. once after the last batch, when no copy holds the film yet.

#include "render.h"

#include <oneapi/tbb/blocked_range2d.h>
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
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/light_samples.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::device::cpu::internal {
namespace {

// A range of a data window's image tiles: rows and columns of the window's grid
// of image tiles, numbered from the top left image tile.
using ImageTileRange = tbb::blocked_range2d<std::int32_t>;

// The number of image tiles `image_tile_size` pixels long that cover `pixels`
// pixels. The last image tile covers pixels only in part when `image_tile_size`
// does not divide them. It is 0 for no pixel.
std::int32_t ImageTilesAcross(std::int32_t pixels,
                              std::int32_t image_tile_size) {
  return pixels <= 0 ? 0 : ((pixels - 1) / image_tile_size) + 1;
}

// The grid of image tiles that covers `window`. Each is of size
// `image_tile_size`, except those cut at the window's right and bottom edges.
// The grid is empty when the window has no pixel.
ImageTileRange ImageTilesOf(
    const contract::product::PixelWindow& window,
    const base::math::Vector2i<base::math::Raster>& image_tile_size) {
  return {0, ImageTilesAcross(window.height(), image_tile_size.y()), 0,
          ImageTilesAcross(window.width(), image_tile_size.x())};
}

// The pixels of the image tile at `row` and `column` of the grid of image tiles
// over `window`, of size `image_tile_size`. The image tile is cut at the
// window's right and bottom edges.
contract::product::PixelWindow ImageTileAt(
    const contract::product::PixelWindow& window,
    const base::math::Vector2i<base::math::Raster>& image_tile_size,
    std::int32_t row, std::int32_t column) [[clang::nonblocking]] {
  const base::math::Point2i<base::math::Raster> first =
      window.first +
      base::math::Vector2i<base::math::Raster>(column * image_tile_size.x(),
                                               row * image_tile_size.y());
  const base::math::Vector2i<base::math::Raster> left = window.end - first;
  return {
      .first = first,
      .end = first + base::math::Vector2i<base::math::Raster>(
                         std::min(image_tile_size.x(), left.x()),
                         std::min(image_tile_size.y(), left.y())),
  };
}

// Renders the batch's samples of the image tiles of `image_tiles`, one after
// another. It renders into `film`, the planes of `state`'s device film. `paths`
// is the calling thread's path buffer.
void RenderImageTiles(const RenderState& state, PathBuffer& paths,
                      std::span<float> film, const ImageTileRange& image_tiles)
    [[clang::nonblocking]] {
  for (std::int32_t row = image_tiles.rows().begin();
       row < image_tiles.rows().end(); ++row) {
    for (std::int32_t column = image_tiles.cols().begin();
         column < image_tiles.cols().end(); ++column) {
      RenderImageTile(
          state, paths,
          ImageTileAt(state.inputs.window, state.image_tile_size, row, column),
          film);
    }
  }
}

// The path buffer of the calling thread, among those of `state`. The
// thread is one of the device's arena. A thread keeps its index while it
// runs a task. No other thread of the arena has the same index.
PathBuffer& PathsOfThisThread(const RenderState& state UMBRA_LIFETIMEBOUND) {
  const auto index =
      static_cast<std::size_t>(tbb::this_task_arena::current_thread_index());
  return *state.paths.at(index);
}

// Copies the device film of `state` into the span it is given. The span is
// no larger than the film.
auto CopyOf(const RenderState& state) {
  return [&state](std::span<float> into) {
    std::ranges::copy(std::span(state.film.planes).first(into.size()),
                      into.begin());
    return std::expected<void, base::core::Error>();
  };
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

// The samples that the threads of `state` dropped since the last call. Each
// thread's count starts again from 0. Runs between two batches, when no
// thread renders.
std::uint64_t TakeDropped(const RenderState& state) {
  std::uint64_t dropped = 0;
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    dropped += std::exchange(paths->dropped, 0);
  }
  return dropped;
}

// The rays that the threads of `state` traced since the last call, by
// kind. Each thread's counts start again from 0. Runs between two batches,
// when no thread renders.
contract::pass::RayCounts TakeRays(const RenderState& state) {
  contract::pass::RayCounts rays;
  for (const std::unique_ptr<PathBuffer>& paths : state.paths) {
    rays += std::exchange(paths->traced, contract::pass::RayCounts());
  }
  return rays;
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

}  // namespace

std::unique_ptr<RenderState> MakeRenderState(
    std::string_view name,
    base::math::Vector2i<base::math::Raster> image_tile_size) {
  UMBRA_ASSERT(
      image_tile_size.x() > 0 && image_tile_size.y() > 0,
      "a device's image tile size is kImageTileSize, or one its maker chose, "
      "which CpuDevice requires to be at least 1");
  auto state = std::make_unique<RenderState>();
  state->image_tile_size = image_tile_size;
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
}

std::expected<void, base::core::Error> RenderBatches(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host) {
  contract::film::FilmHandOff hand_off(frame, state.inputs.layout, host);
  const auto copy = CopyOf(state);
  const std::span<float> film(state.film.planes);
  const ImageTileRange image_tiles =
      ImageTilesOf(state.inputs.window, state.image_tile_size);
  state.batch_size.ForProduct(state.inputs.layout.pixels);
  auto result = passes.counter->ForEachBatch(
      state.batch_size, *passes.log,
      [&](const contract::film::PassBatch& batch)
          -> std::expected<void, base::core::Error> {
        // Between two batches. The image tiles read the batch's passes and
        // counts from the device's render state, not from this thread's stack.
        hand_off.Rendering(batch);
        state.inputs.passes = batch;
        state.inputs.counts = {
            .before = base::quantity::SamplesIn(hand_off.passes()),
            .batch = base::quantity::SamplesIn(batch.size()),
        };
        const RenderState& read = state;
        // The threads ask oneTBB for their index here, outside the code marked
        // nonblocking, since oneTBB's functions have no such mark.
        // RenderImageTiles is nonblocking, and all the rendering is in it.
        tbb::parallel_for(
            image_tiles, [&read, film](const ImageTileRange& range) {
              RenderImageTiles(read, PathsOfThisThread(read), film, range);
            });
        passes.log->Dropped(base::quantity::SampleTotal(TakeDropped(state)));
        passes.log->Traced(TakeRays(state));
        return hand_off.AfterBatch(batch, copy);
      },
      [&] { return hand_off.BeforeWait(copy); });
  if (result.has_value()) {
    result = hand_off.AtTheEnd(copy);
  }
  if (!result.has_value()) {
    passes.counter->Lose(hand_off.Lost());
  }
  return result;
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
  const RenderState& read = state;
  const std::span<float> film(state.film.planes);
  tbb::parallel_for(ImageTilesOf(window, state.image_tile_size),
                    [&read, film](const ImageTileRange& range) {
                      RenderImageTiles(read, PathsOfThisThread(read), film,
                                       range);
                    });
  LinkRecords(state, Records::kWithout);
  state.inputs.learning = nullptr;
  std::ignore = TakeDropped(state);
  std::ignore = TakeRays(state);
  const std::span<const contract::pass::LightSample> kept =
      std::span(state.learned).first(output.taken.load());
  return {kept.begin(), kept.end()};
}

}  // namespace umbra::device::cpu::internal
