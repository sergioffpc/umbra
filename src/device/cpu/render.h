// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders a render product, one image of a frame.
//
// What the device renders. Every pixel is the mean of many samples, and each
// sample is one path of light (src/render/backend/integrator/README.md). One
// sample of every pixel is a sample pass. The devices of a render share the
// passes of a product: each takes a few at a time, a batch, from one counter
// (include/umbra/contract/pass/pass_counter.h). The device takes the mean of
// each batch into its device film, which holds the mean of all the samples that
// it has rendered (include/umbra/render/backend/pixel/accumulation.h). When no
// pass is left, the device hands its film to the host, which joins the films of
// all the devices (include/umbra/contract/film/host_film.h).
//
// Image tiles. A batch has to be shared among the device's threads. The device
// cuts the pixels that it renders, the data window, into small squares of
// kImageTileSize pixels, the image tiles. It numbers them along the path that
// the frame parameters choose (include/umbra/contract/product/image_tiles.h).
// oneTBB splits the numbers into runs of consecutive ones, and hands the runs
// out to the threads. A thread renders the image tiles of its run one after
// another, each through every pass of the batch. A thread that has no run left
// takes half of what is left of another's, which is called stealing. Along a
// Hilbert path, consecutive image tiles are neighbors, so each run is a compact
// patch of the image:
//
//   ┌────┬────┬────┬────┐
//   │ A  │ A  │ D  │ D  │     A, B, C, D: the thread that renders
//   ├────┼────┼────┼────┤     the image tile, in runs of 4 numbers
//   │ A  │ A  │ D  │ D  │     along the Hilbert path of 4 × 4
//   ├────┼────┼────┼────┤
//   │ B  │ B  │ C  │ C  │
//   ├────┼────┼────┼────┤
//   │ B  │ B  │ C  │ C  │
//   └────┴────┴────┴────┘
//
// No thread writes anything that another reads while it takes an image tile:
// the numbers are made before the batches, and the runs are oneTBB's own.
//
// Why squares, and why small ones
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md):
//
// - The camera rays of pixels close together go almost the same way. They meet
//   the same boxes of the BVHs, which stay in the core's caches from one ray to
//   the next.
// - The pixels of an image tile are few enough to stay in those caches too.
// - Some image tiles take longer than others. With many small image tiles, a
//   thread that has an easy one takes another, and no thread waits long.
//
// Within an image tile, the thread carries many paths at once, in a buffer of
// its own (src/device/cpu/paths.h).
//
// What a batch reads. A batch reads only the device's render state, which lies
// in the memory of the device's NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md). A batch allocates
// nothing and takes no lock (docs/adr/0003-no-allocations-on-the-hot-path.md).
// The render state holds these:
//
// - the copies of the prims, and their BVHs (src/device/cpu/held.h);
// - the device film;
// - the sampler's cache, the tables from which the random numbers are made
//   (include/umbra/render/backend/sampler/sampler.h);
// - the spectral tables, which turn colors into spectra and back
//   (include/umbra/render/backend/spectrum/spectral_tables.h);
// - the frame's guiding field, if the device has one: where light comes from
//   in each part of the scene, which the bounces of the paths follow
//   (include/umbra/render/backend/integrator/guided_bsdf.h);
// - the buffers of paths;
// - what the product and the batch give: the camera, the window of pixels, its
//   numbered image tiles, and the passes.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "held.h"
#include "learning.h"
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
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/guiding/field_arrays.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// What a CPU device renders with, besides its prims and BVHs. The tables are
// empty until the first render.
struct Film {
  // The sampler's tables, kSamplerCacheSize bytes once initialized. They
  // are the same for every product.
  std::vector<std::byte> sampler_cache;
  // The tables of the uplift and the observer. They are the same for every
  // product.
  std::unique_ptr<render::backend::spectrum::SpectralTables> UMBRA_NULLABLE
      spectral_tables;
  // The device film: one plane after another, of float32, as
  // contract::film::FilmLayout says. It is as large as the largest product
  // rendered so far, and never shrinks.
  std::vector<float> planes;
};

// What a product and a batch give to every image tile. StartProduct writes the
// product's part, and RenderBatches the batch's part, between two batches. The
// image tiles only read it.
struct BatchInputs {
  // A copy of the product's camera model, fixed while the product renders.
  render::backend::camera::CameraModel camera;
  // Where each var's plane lies in the device film, and the var's channels.
  // Fixed while the product renders.
  contract::film::FilmLayout layout;
  // The product's data window, which the device film covers.
  contract::product::PixelWindow window;
  // The image tiles of the window, by their numbers in the product's image
  // tile order. Fixed while the product renders.
  std::vector<contract::product::PixelWindow> image_tiles;
  // The frame's number in the run. The frame's samples are drawn by it.
  // Fixed while the product renders.
  base::quantity::FrameIndex frame;
  // The batch's passes. Each pixel draws one sample per pass.
  contract::film::PassBatch passes{};
  // How many passes the device film holds before the batch, and how many the
  // batch has.
  contract::film::PassCounts counts;
  // The view of the frame's guiding field, which RenderState::field holds, or
  // none when the device has no field. Fixed while the product renders.
  std::optional<render::backend::guiding::GuidingField> field;
  // Where a learning render puts its light samples, or null for a render of
  // an image (TraceToLearn).
  LearningOutput* UMBRA_NULLABLE learning = nullptr;
};

// Everything that a CPU device's batches read. The state, and all that it
// points at, is made on the device's arena. So a batch reads only memory of the
// device's NUMA node.
struct RenderState {
  // The device's copies of the prims, their BVHs and the TLAS.
  Held held;
  // The device film, sampler's cache and spectral tables, kept across
  // renders.
  Film film;
  // The guiding field of the frame, copied into the node's memory, or none.
  // The frame pipeline hands it over after the commit, which drops the one
  // before (CpuDevice::Guide). It stays fixed while the frame renders.
  std::optional<render::backend::guiding::FieldArrays> field;
  // The product and the batch that the device renders.
  BatchInputs inputs;
  // One buffer of paths per thread of the arena, by the thread's index in the
  // arena. They are made as the first product starts. No path in them is read
  // before it is written.
  std::vector<std::unique_ptr<PathBuffer>> paths;
  // One buffer of bounce records per thread of the arena, by the thread's
  // index, for a learning render. They are made as the first learning render
  // starts.
  std::vector<std::unique_ptr<BounceRecords>> records;
  // The light samples of a learning render, with room for every sample that
  // it may keep (render::backend::integrator::LightSampleRoom). It is made as
  // the first learning render starts, and again only for a larger one.
  std::vector<contract::pass::LightSample> learned;
  // The size of the device's image tiles, in pixels across and down. At least 1
  // each way.
  base::math::Vector2i<base::math::Raster> image_tile_size =
      contract::product::kImageTileSize;
  // How many passes the device takes at a time. It keeps the device's time per
  // sample for the whole run, from one product to the next
  // (include/umbra/contract/pass/batch_size.h).
  contract::pass::BatchSize batch_size;
};

// A device's render state that holds nothing yet, made on the arena of the
// calling thread. Its image tiles are `image_tile_size` pixels across and down,
// at least 1 each way. Logs the NUMA node that the state lies on, as the device
// `name`, at debug level.
[[nodiscard]] std::unique_ptr<RenderState> MakeRenderState(
    std::string_view name,
    base::math::Vector2i<base::math::Raster> image_tile_size);

// Readies `state` to render the product that `frame` describes. It runs on the
// device's arena. The product is seen by `camera`, and its device film has the
// layout `layout`. StartProduct does these:
// - it makes the sampler's cache and the spectral tables, the first time;
// - it makes a larger device film, when the one there is too small;
// - it makes the threads' buffers of paths, the first time;
// - it copies the camera, the layout, the window and the frame's number into
//   the state's inputs, with the view of the frame's guiding field;
// - it numbers the window's image tiles in the frame's image tile order.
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

// Renders batches of passes into the device film of `state`, until the counter
// has no pass left. It runs on the device's arena, after StartProduct has
// readied `state` for `frame`.
// - It takes each batch from `passes`' counter, and records it in `passes`'
//   log.
// - It copies the device film into `host` when contract::film::FilmHandOff says
//   so.
//
// Fails as PassCounter::ForEachBatch does. The passes that the device took and
// that `host` does not hold are then lost, and it tells the counter which they
// are (PassCounter::Lose).
[[nodiscard]] std::expected<void, base::core::Error> RenderBatches(
    RenderState& state, const contract::product::FrameParameters& frame,
    const BatchSource& passes, contract::film::HostFilm& host);

// Renders the passes `passes` of the image that `frame` describes, as
// RenderBatches would render them into the device film, and returns a light
// sample of each of the first contract::pass::kMostSampledBounces bounces of
// each path (src/device/cpu/learning.h). It runs on the device's arena, after
// StartProduct has readied `state` for `frame`. Before the render, it makes
// the bounce records of each thread at the first call, and the state's array
// of light samples when it has less room than the render may keep
// (RenderState::learned). So the units of a learning phase reuse one array.
// It returns a copy of the samples that the render kept.
[[nodiscard]] std::vector<contract::pass::LightSample> TraceToLearn(
    RenderState& state, const contract::film::PassBatch& passes,
    std::string_view name);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
