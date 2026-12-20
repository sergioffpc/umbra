// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders a render product
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). This
// file covers three parts:
//
// - the device film, sampler's cache and spectral tables, in the memory of
//   the device's NUMA node;
// - the batches of sample passes that the device takes from the counter
//   every device shares;
// - the hand-off of the device film to the host.
//
// Each sample of a pixel is one path, which carries direct light
// (include/umbra/render/backend/integrator/direct_light.h). The mean of a
// batch's paths joins the pixel's running mean
// (include/umbra/render/backend/pixel/accumulation.h).
//
// A batch is one pass or more over every pixel. The device cuts the batch
// into square tiles of the data window. One thread of the arena renders a
// tile through every pass of the batch, and then takes another tile. Tiles
// help in two ways
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md):
//
// - The rays of a tile start side by side, so they meet the same nodes of
//   the BVHs.
// - A tile's pixels are few enough to stay in the core's caches.
//
// Within a tile, the thread carries its paths through the wavefront stages,
// in a path buffer of its own (src/device/cpu/paths.h).
//
// include/umbra/contract/pass/pass_counter.h explains sample passes and the
// counter that devices share. src/device/cpu/trace.h explains how a ray is
// traced.
//
// Within a batch, the render neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md). It reads only the
// device's render state, made on the device's arena
// (docs/adr/0013-devices-render-from-their-own-memory.md):
//
// - the BVHs;
// - the device film;
// - the sampler's cache;
// - the spectral tables
//   (include/umbra/render/backend/spectrum/spectral_tables.h);
// - a copy of what the product and the batch give the device.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>
#include <vector>

#include "held.h"
#include "paths.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What a CPU device renders with, besides its BVHs:
//
// - the sampler's cache and the spectral tables, empty until the first
//   render;
// - the device film: the planes of the render vars of the product that
//   renders, one after another, each laid out as its render buffer.
struct Film {
  // The sampler's tables, kSamplerCacheSize bytes once initialized. They
  // are the same for every product.
  std::vector<std::byte> sampler_cache;
  // The tables of the uplift and the observer. They are the same for every
  // product.
  std::unique_ptr<render::backend::spectrum::SpectralTables> UMBRA_NULLABLE
      spectral_tables;
  // The planes, in float32. They are as large as the largest product
  // rendered so far. They grow, and never shrink.
  std::vector<float> planes;
};

// What every tile of a batch reads, besides the device's BVHs, device film,
// sampler's cache and spectral tables. StartProduct writes the product's
// part. RenderBatches writes the batch's part, between two batches. The
// tiles only read it.
struct BatchInputs {
  // A copy of the product's camera model, fixed while the product renders.
  render::backend::camera::CameraModel camera;
  // Where each var's plane lies in the device film, and the var's channels.
  // Fixed while the product renders.
  contract::film::FilmLayout layout;
  // The product's data window, which the device film covers.
  contract::product::PixelWindow window;
  // The frame's number in the run. The frame's samples are drawn by it.
  // Fixed while the product renders.
  base::quantity::FrameIndex frame;
  // The batch's passes. Each pixel draws one sample per pass.
  contract::film::PassBatch passes{};
  // The passes that the device film holds before the batch, and the
  // batch's passes.
  contract::film::PassCounts counts;
};

// Everything a CPU device's batches read: the device's copies and BVHs, its
// device film, sampler's cache and spectral tables, and the inputs of the
// batch it renders. The state, and everything it points at, is made on the
// device's arena. So a batch reads only memory that the device allocated on
// its NUMA node.
struct RenderState {
  // The device's copies of the prims, their BVHs and the TLAS.
  Held held;
  // The device film, sampler's cache and spectral tables, kept across
  // renders.
  Film film;
  // The product and the batch that the device renders.
  BatchInputs inputs;
  // The paths of each thread of the arena, by the thread's index in the
  // arena. They are made as the first product starts, and never read before
  // they are written.
  std::vector<std::unique_ptr<PathBuffer>> paths;
  // The size of the device's tiles, in pixels across and down. At least 1
  // each way.
  base::math::Vector2i<base::math::Raster> tile_size = kTileSize;
  // The size of the device's batches. It keeps the device's time per
  // sample from one product to the next, for the whole run.
  contract::pass::BatchSize batch_size;
};

// A device's render state that holds nothing yet, made on the arena of the
// calling thread. Its tiles are `tile_size` pixels across and down, at least
// 1 each way. Logs
// the NUMA node the state lies on, as the device `name`, at debug level.
[[nodiscard]] std::unique_ptr<RenderState> MakeRenderState(
    std::string_view name, base::math::Vector2i<base::math::Raster> tile_size);

// Readies `state`, on the device's arena, to render the product that
// `frame` describes. The product is seen by `camera`, and has a device film
// of `layout` over its data window. StartProduct does these:
//
// - It initializes the sampler's cache and the spectral tables, the first
//   time.
// - It grows the device film when the film is too small.
// - It makes the threads' path buffers, the first time.
// - It copies the camera, the layout, the window and the frame's number
//   into the state's inputs.
//
// Logs the NUMA node of what it allocates, as the device `name`, at debug
// level.
void StartProduct(RenderState& state,
                  const render::backend::camera::CameraModel& camera,
                  const contract::film::FilmLayout& layout,
                  const contract::product::FrameParameters& frame,
                  std::string_view name);

// Where a device takes its batches of passes from, and records them.
struct BatchSource {
  // The counter every device of the product takes passes from.
  contract::pass::PassCounter* counter;
  // The device's own log of the batches it renders.
  contract::pass::BatchLog* log;
};

// Renders batches of passes into the device film of `state`, on the arena
// it runs in. StartProduct readied `state` for `frame`.
//
// - It takes each batch from `passes`' counter, and records the batch in
//   `passes`' log.
// - It writes the device film into `host` as a contract::film::FilmHandOff of
//   `frame` decides.
//
// Returns when the counter has no pass left. Fails as
// PassCounter::ForEachBatch does, once it has told the counter the passes it
// lost (PassCounter::Lose).
[[nodiscard]] std::expected<void, base::core::Error> RenderBatches(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
