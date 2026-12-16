// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders the sample passes of a product. See
// src/device/cpu/render.h for what it renders and the placeholder
// integrator.
//
// How:
//
// 1. MakeRenderState, on the arena, allocates the state every batch reads,
//    so with the node's memory policy, and logs where it lies.
// 2. StartProduct, on the arena, initializes the sampler's cache and the
//    spectral tables at the first render and grows the film when the
//    product needs more floats, each first touched, so placed, on the node,
//    logs where it lies, and copies the product's camera model, film
//    layout, data window and frame number into the batch's inputs.
// 3. RenderBatches takes batches of about device::kBatchTarget from the
//    counter and writes each batch's passes and counts into the inputs;
//    within a batch, oneTBB hands the data window's tiles out to the
//    arena's threads, each reading only the device's state. It splits the
//    grid of tiles, not of pixels, so that every tile is a whole square,
//    cut only by the window's right and bottom edges, and a thread out of
//    tiles steals a block of neighboring ones.
// 4. For each pixel of a tile, the placeholder pixel generates the camera
//    rays of the batch's samples, traces each to its first hit, looks up
//    the base color of what it meets, reduces its spectrum at the sample's
//    wavelengths to XYZ and averages them, and the average is
//    taken into each var's plane of the film as a running mean over the
//    samples the pixel's count holds, and the count grows by the batch's.
// 5. The film and the ranges of the passes it holds are copied into the
//    host's film as device::FilmHandOff decides: after the batch that
//    follows a copy request, and once after the last batch when no copy
//    holds it yet.

#include "render.h"

#include <oneapi/tbb/blocked_range2d.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "held.h"
#include "trace.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/memory_policy.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/placeholder.h"
#include "umbra/math/direction.h"
#include "umbra/math/ray.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"

namespace umbra::device::cpu::internal {
namespace {

// The first hit of `ray` in what `held` traces: its distance in meters,
// since a camera ray's direction is of unit length, its normal, and the base
// color of what it meets and its kind; FirstHit's no-hit value on a miss.
integrator::FirstHit TraceFirstHit(const Held& held,
                                   const camera::CameraRay& ray)
    [[clang::nonblocking]] {
  const std::optional<Hit> hit =
      Intersect(held.top.get(), held.placements,
                {
                    .origin = ray.origin,
                    .direction = ray.direction.AsVector(),
                    .time = ray.time,
                    .t_min = ray.t_min,
                    .t_max = ray.t_max,
                });
  if (!hit.has_value()) {
    return {};
  }
  return {
      .distance = math::DistanceAlong(ray.direction, hit->parameter),
      .normal = hit->normal,
      .base_color = BaseColorOf(held, *hit),
      .kind = hit->kind == HitKind::kLight
                  ? spectrum::SpectralKind::kIlluminant
                  : spectrum::SpectralKind::kReflectance,
  };
}

// A range of a data window's tiles: rows and columns of its grid of tiles,
// numbered from its top left one.
using TileRange = tbb::blocked_range2d<std::int32_t>;

// The tiles of side `tile_size` that cover `pixels` pixels, the last one
// partly when `tile_size` does not divide them; none for no pixel.
std::int32_t TilesAcross(std::int32_t pixels, std::int32_t tile_size) {
  return pixels <= 0 ? 0 : ((pixels - 1) / tile_size) + 1;
}

// The pixels of the tile at `row` and `column` of the grid of tiles of side
// `tile_size` over `window`: a square, cut at the window's right and bottom
// edges.
device::PixelWindow TileAt(const device::PixelWindow& window,
                           std::int32_t tile_size, std::int32_t row,
                           std::int32_t column) [[clang::nonblocking]] {
  const std::int32_t x_min = window.x_min + (column * tile_size);
  const std::int32_t y_min = window.y_min + (row * tile_size);
  return {
      .x_min = x_min,
      .y_min = y_min,
      .x_end = x_min + std::min(tile_size, window.x_end - x_min),
      .y_end = y_min + std::min(tile_size, window.y_end - y_min),
  };
}

// Renders the batch's samples, of every pass of it, of every pixel of
// `tile`, part of the data window, and takes each pixel's mean of them into
// `film`, the planes of `state`'s film, reading nothing else.
void RenderTile(const RenderState& state, std::span<float> film,
                const device::PixelWindow& tile) [[clang::nonblocking]] {
  const BatchInputs& inputs = state.inputs;
  const integrator::PixelSampling sampling{
      .camera = &inputs.camera,
      .sampler_cache = state.film.sampler_cache.data(),
      .spectral_tables = state.film.spectral_tables.get(),
      .frame = inputs.frame,
      .passes = inputs.passes,
  };
  const auto trace =
      [&held = state.held](const camera::CameraRay& ray)
          [[clang::nonblocking]] { return TraceFirstHit(held, ray); };
  for (std::int32_t row = tile.y_min; row < tile.y_end; ++row) {
    for (std::int32_t column = tile.x_min; column < tile.x_end; ++column) {
      film::AccumulatePixel(
          integrator::PlaceholderPixel(sampling, column, row, trace),
          inputs.counts, device::PixelIndex(inputs.window, column, row),
          inputs.layout, film);
    }
  }
}

// Renders the batch's samples of the tiles of `tiles`, one after another,
// into `film`, as RenderTile does.
void RenderTiles(const RenderState& state, std::span<float> film,
                 const TileRange& tiles) [[clang::nonblocking]] {
  for (std::int32_t row = tiles.rows().begin(); row < tiles.rows().end();
       ++row) {
    for (std::int32_t column = tiles.cols().begin();
         column < tiles.cols().end(); ++column) {
      RenderTile(state, film,
                 TileAt(state.inputs.window, state.tile_size, row, column));
    }
  }
}

// Copies the film of `state` into the span it is given, no larger than the
// film.
auto CopyOf(const RenderState& state) {
  return [&state](std::span<float> into) {
    std::ranges::copy(std::span(state.film.planes).first(into.size()),
                      into.begin());
    return std::expected<void, core::Error>();
  };
}

// Logs, at debug level, the NUMA node of `what`, which `device` allocated
// and touched at `address`.
void LogNode(std::string_view device, std::string_view what,
             const void* const address) {
  if (!core::IsLogEnabled(core::LogComponent::kDevice,
                          core::LogLevel::kDebug)) {
    return;
  }
  const auto node = core::NodeOfPage(address);
  UMBRA_LOG_DEBUG(kDevice, "{}: {} on NUMA node {}", device, what,
                  node.has_value()
                      ? std::format("{}", *node)
                      : std::format("unknown ({})", node.error().message()));
}

// Readies `film` to hold a film of `layout`: its sampler's cache and its
// spectral tables, the first time, and planes large enough, each first touched,
// so placed, by the calling thread of the arena. Logs, as the device `name`,
// where each lies.
void PrepareFilm(Film& film, const device::FilmLayout& layout,
                 std::string_view name) {
  if (film.sampler_cache.empty()) {
    film.sampler_cache.resize(sampling::kSamplerCacheSize);
    sampling::InitializeSamplerCache(film.sampler_cache);
    LogNode(name, "sampler cache", film.sampler_cache.data());
  }
  if (film.spectral_tables == nullptr) {
    film.spectral_tables = std::make_unique<spectrum::SpectralTables>();
    spectrum::InitializeSpectralTables(*film.spectral_tables);
    LogNode(name, "spectral tables", film.spectral_tables.get());
  }
  if (film.planes.size() < layout.floats) {
    film.planes = std::vector<float>(layout.floats);
    LogNode(name, "film", film.planes.data());
  }
}

}  // namespace

std::unique_ptr<RenderState> MakeRenderState(std::string_view name,
                                             std::int32_t tile_size) {
  UMBRA_ASSERT(tile_size > 0,
               "a device's tile size is kTileSize, or one its maker chose, "
               "which CpuDevice requires to be at least 1");
  auto state = std::make_unique<RenderState>();
  state->tile_size = tile_size;
  LogNode(name, "render state", state.get());
  return state;
}

void StartProduct(RenderState& state, const camera::CameraModel& camera,
                  const device::FilmLayout& layout,
                  const device::FrameParameters& frame, std::string_view name) {
  PrepareFilm(state.film, layout, name);
  state.inputs.camera = camera;
  state.inputs.layout = layout;
  state.inputs.window = frame.image.window;
  state.inputs.frame = frame.number;
}

std::expected<void, core::Error> RenderBatches(
    RenderState& state, const device::FrameParameters& frame,
    const BatchSource& passes, device::HostFilm& host) {
  device::FilmHandOff hand_off(frame, state.inputs.layout, host);
  const auto copy = CopyOf(state);
  const std::span<float> film(state.film.planes);
  const TileRange tiles(
      0, TilesAcross(state.inputs.window.height(), state.tile_size), 0,
      TilesAcross(state.inputs.window.width(), state.tile_size));
  auto result = passes.counter->ForEachBatch(
      device::BatchSize(), *passes.log,
      [&](const device::PassBatch& batch) -> std::expected<void, core::Error> {
        // Between two batches: the tiles read the batch's passes and counts
        // from the device's render state, not from this thread's stack.
        state.inputs.passes = batch;
        state.inputs.counts = {
            .before = hand_off.passes(),
            .batch = batch.size(),
        };
        const RenderState& read = state;
        tbb::parallel_for(tiles, [&read, film](const TileRange& range)
                                     [[clang::nonblocking]] {
                                       RenderTiles(read, film, range);
                                     });
        return hand_off.AfterBatch(batch, copy);
      },
      [&] { return hand_off.BeforeWait(copy); });
  if (!result.has_value()) {
    return result;
  }
  return hand_off.AtTheEnd(copy);
}

}  // namespace umbra::device::cpu::internal
