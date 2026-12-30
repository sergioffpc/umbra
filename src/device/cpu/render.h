// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders a render product, one image of a frame.
//
// What the device renders. Every pixel is the mean of many samples, and each
// sample is one path of light (src/render/backend/integrator/README.md). One
// sample of every pixel is a sample pass. The devices of a render share the
// work of a product in zones: runs of the image's image tiles, with the passes
// left of each of them (include/umbra/contract/pass/zone_feed.h). The
// device takes the mean of each image tile's samples into its device film,
// which holds the mean of all the samples that it has rendered
// (include/umbra/render/backend/pixel/accumulation.h). The device hands its
// film to the host, which joins the films of all the devices
// (include/umbra/contract/film/host_film.h).
//
// Image tiles. The device cuts the pixels that it renders, the data window,
// into small squares of kImageTileSize pixels, the image tiles. It numbers them
// along the path that the frame parameters choose
// (include/umbra/contract/product/image_tiles.h). A zone is a run of
// consecutive numbers. Each thread of the device takes the next image tile of
// the zones the device holds, and renders it through all the passes of its
// zone. Then it takes the next one (src/device/cpu/zone_render.h). Along a
// Hilbert path, consecutive image tiles are neighbors, so the threads render a
// compact patch of the image at a time:
//
//   ┌────┬────┬────┬────┐
//   │ 0  │ 1  │ 14 │ 15 │     the numbers of the image tiles along the
//   ├────┼────┼────┼────┤     Hilbert path of 4 × 4; zones of 4 image
//   │ 3  │ 2  │ 13 │ 12 │     tiles are the four quarters
//   ├────┼────┼────┼────┤
//   │ 4  │ 7  │ 8  │ 11 │
//   ├────┼────┼────┼────┤
//   │ 5  │ 6  │ 9  │ 10 │
//   └────┴────┴────┴────┘
//
// Why squares, and why small ones, each through all its passes
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md,
// docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md):
//
// - The camera rays of pixels close together go almost the same way. They meet
//   the same boxes of the BVHs, and the same textures, which stay in the core's
//   caches from one ray to the next, and from one pass to the next.
// - The pixels of an image tile are few enough to stay in those caches too.
// - Some image tiles take longer than others. With many small image tiles, a
//   thread that has an easy one takes another, and no thread waits long.
//
// A learning render, which traces some passes of the whole image to learn the
// guiding field, hands the image tiles of the window out to the threads in
// runs of consecutive numbers, each through every pass it traces.
//
// Within an image tile, the thread carries many paths at once, in a buffer of
// its own (src/device/cpu/paths.h).
//
// What a render reads. An image tile reads only the device's render state,
// which lies in the memory of the device's NUMA node
// (docs/adr/0013-devices-render-from-their-own-memory.md). An image tile's
// render allocates nothing and takes no lock
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
// - what the product gives: the camera, the window of pixels, and its numbered
//   image tiles.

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
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/zone_size.h"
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

// What a product gives to every image tile, and the passes of a learning
// render. StartProduct writes the product's part, and TraceToLearn the passes.
// The image tiles only read it.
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
  // The passes of a learning render. Each pixel draws one sample per pass.
  contract::film::PassBatch passes{};
  // How many passes the device film holds before them, and how many they
  // are.
  contract::film::PassCounts counts;
  // The view of the frame's guiding field, which RenderState::field holds, or
  // none when the device has no field. Fixed while the product renders.
  std::optional<render::backend::guiding::GuidingField> field;
  // The same view when the product has a guiding var, whose pixels show the
  // field's main direction at each first surface, and none otherwise. Fixed
  // while the product renders.
  std::optional<render::backend::guiding::GuidingField> shown_field;
};

// Everything that a CPU device's renders read. The state, and all that it
// points at, is made on the device's arena. So a render reads only memory of
// the device's NUMA node.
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
  // The product that the device renders.
  BatchInputs inputs;
  // One buffer of paths per thread of the arena, by the thread's index in the
  // arena. They are made as the first product starts. No path in them is read
  // before it is written.
  std::vector<std::unique_ptr<PathBuffer>> paths;
  // One buffer of bounce records per thread of the arena, by the thread's
  // index, for a learning render. They are made as the first learning render
  // starts. Each also holds where its thread's samples lie in `learned`.
  std::vector<std::unique_ptr<BounceRecords>> records;
  // The light samples of a learning render, with room for every sample that
  // it may keep (render::backend::integrator::LightSampleRoom). It is made as
  // the first learning render starts, and again only for a larger one. Each
  // thread fills places of it that no other thread writes
  // (src/device/cpu/learning.h).
  std::vector<contract::pass::LightSample> learned;
  // The size of the device's zones (src/device/cpu/zone_render.h). Its time
  // lasts the run. MakeRenderState sets its first zone and its image tiles.
  contract::pass::ZoneSize zone_size{base::quantity::ImageTileCount(1),
                                     base::quantity::PixelCount(1)};
  // The size of the device's image tiles, in pixels across and down. At least 1
  // each way.
  base::math::Vector2i<base::math::Raster> image_tile_size =
      contract::product::kImageTileSize;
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

// Where a device takes its zones from, and records them.
struct BatchSource {
  // The counter every device of the product takes zones from.
  contract::pass::ImageTileCounter* counter;
  // The device's own log of what it renders.
  contract::pass::BatchLog* log;
};

// The path buffer of the calling thread, among those of `state`. The thread is
// one of the device's arena. A thread keeps its index while it runs a task. No
// other thread of the arena has the same index.
[[nodiscard]] PathBuffer& PathsOfThisThread(
    const RenderState& state UMBRA_LIFETIMEBOUND);

// The samples that the threads of `state` dropped since the last call. Each
// thread's count starts again from 0. Runs when no thread renders.
[[nodiscard]] std::uint64_t TakeDropped(const RenderState& state);

// The rays that the threads of `state` traced since the last call, by kind.
// Each thread's counts start again from 0. Runs when no thread renders.
[[nodiscard]] contract::pass::RayCounts TakeRays(const RenderState& state);

// Renders the passes `passes` of the image that `frame` describes into the
// device film, over the whole image, and returns a light
// sample of each of the first contract::pass::kMostSampledBounces bounces of
// each path (src/device/cpu/learning.h). It runs on the device's arena, after
// StartProduct has readied `state` for `frame`. Before the render, it makes
// the bounce records of each thread at the first call, and the state's array
// of light samples when it has less room than the render may keep
// (RenderState::learned). So the units of a learning phase reuse one array.
// It gives each image tile places of its own in the array, and makes room in
// each thread's list of the places that it fills for one entry per image
// tile. So the render allocates nothing. It returns a copy of the samples
// that the render kept: what each thread put in its places, one thread after
// another.
[[nodiscard]] std::vector<contract::pass::LightSample> TraceToLearn(
    RenderState& state, const contract::film::PassBatch& passes,
    std::string_view name);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
