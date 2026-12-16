// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders a render product: its film, sampler's cache and
// spectral tables, in its node's memory, the batches of sample passes it takes
// from the counter every device shares, and the hand-off of its film to the
// host (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
//
// Each sample of a pixel is one path, which carries direct light
// (include/umbra/integrator/direct_light.h). The mean of a batch's paths joins
// the pixel's running mean (include/umbra/film/accumulation.h).
//
// A batch is one pass or more over every pixel. It is cut into square tiles of
// the data window. One thread of the arena renders a tile through every pass of
// the batch, and then takes another tile. The rays of a tile start side by
// side, so they meet the same nodes of the BVHs. The tile's pixels are few
// enough to stay in the core's caches
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
// Within a tile, the thread carries its paths through stages, in a buffer of
// its own (src/device/cpu/paths.h).
//
// See include/umbra/device/pass_counter.h for sample passes and the counter
// devices share, and src/device/cpu/trace.h for how a ray is traced.
//
// Within a batch the render neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md), and reads only the
// device's render state, made on its arena: its BVHs, its film, its
// sampler's cache, its spectral tables (include/umbra/spectrum/
// spectral_tables.h) and a copy of what the product and the batch give it
// (docs/adr/0013-devices-render-from-their-own-memory.md).

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <vector>

#include "held.h"
#include "paths.h"
#include "umbra/camera/camera_rays.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What a CPU device renders with, besides its BVHs: the sampler's cache and
// the spectral tables, empty until the first render, and the film, the
// planes of the render vars of the product rendering, one after another,
// each laid out as its render buffer.
struct Film {
  // The sampler's tables, kSamplerCacheSize bytes once initialized; the
  // same for every product.
  std::vector<std::byte> sampler_cache;
  // The tables of the uplift and the observer; the same for every product.
  std::unique_ptr<spectrum::SpectralTables> UMBRA_NULLABLE spectral_tables;
  // The planes, float32, as large as the largest product rendered so far:
  // it grows, never shrinks.
  std::vector<float> planes;
};

// What every tile of a batch reads besides the device's BVHs, film,
// sampler's cache and spectral tables. StartProduct writes the product's
// part, RenderBatches the batch's, between two batches; the tiles only read
// it.
struct BatchInputs {
  // A copy of the product's camera model, fixed while the product renders.
  camera::CameraModel camera;
  // Where each var's plane lies in the film, and its channels; fixed while
  // the product renders.
  device::FilmLayout layout;
  // The product's data window, which the film covers.
  device::PixelWindow window;
  // The frame's number in the run, which its samples are drawn by; fixed
  // while the product renders.
  std::uint32_t frame = 0;
  // The batch's passes: each pixel draws one sample per pass.
  device::PassBatch passes{.first = 0, .end = 0};
  // The passes the film holds before the batch, and the batch's.
  device::PassCounts counts;
};

// Everything a CPU device's batches read: its copies and BVHs, its film,
// sampler's cache and spectral tables, and the inputs of the batch it renders.
// Made on the device's arena, as everything it points at is, so that a batch
// reads only memory the device allocated on its NUMA node.
struct RenderState {
  // Its copies of the prims, their BVHs and the TLAS.
  Held held;
  // Its film, sampler's cache and spectral tables, kept across renders.
  Film film;
  // The product and the batch it renders.
  BatchInputs inputs;
  // The paths of each thread of the arena, by the thread's index in it. Made as
  // the first product starts, and never read before they are written.
  std::vector<std::unique_ptr<PathBuffer>> paths;
  // The side of its tiles, in pixels; at least 1.
  std::int32_t tile_size = kTileSize;
};

// A device's render state, holding nothing, whose tiles are `tile_size`
// pixels a side, at least 1, made on the arena of the calling thread. Logs,
// as the device `name` at debug level, the NUMA node it lies on.
[[nodiscard]] std::unique_ptr<RenderState> MakeRenderState(
    std::string_view name, std::int32_t tile_size);

// Readies `state`, on the device's arena, to render the product `frame`
// describes, of `camera`, with a film of `layout` over its data window:
// initializes the sampler's cache and the spectral tables the first time, grows
// the film when it is too small, and copies the camera, the layout, the window
// and the frame's number into its inputs. It also makes the threads' path
// buffers the first time. Logs, as the device `name` at debug level, the NUMA
// node of what it allocates.
void StartProduct(RenderState& state, const camera::CameraModel& camera,
                  const device::FilmLayout& layout,
                  const device::FrameParameters& frame, std::string_view name);

// Where a device takes its batches of passes from, and records them.
struct BatchSource {
  // The counter every device of the product takes passes from.
  device::PassCounter* counter;
  // The device's own log of the batches it renders.
  device::BatchLog* log;
};

// Renders the batches of passes it takes from `passes`' counter, recording
// each into its log, on the arena it runs in, into the film of `state`,
// which StartProduct readied for `frame`, and writes the film into `host` as
// a device::FilmHandOff of `frame` decides. Returns when the counter has no
// pass left; fails as PassCounter::ForEachBatch does.
[[nodiscard]] std::expected<void, core::Error> RenderBatches(
    RenderState& state, const device::FrameParameters& frame,
    const BatchSource& passes, device::HostFilm& host);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
