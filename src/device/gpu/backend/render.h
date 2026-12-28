// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a render product, one image file, with its path tracer.
// paths.h says what the GPU does for each sample. This file is the
// host's side: it gives the GPU its memory, queues the launches, and fetches
// the result.
//
// What the GPU holds to render, all in its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md):
// - its pipeline, the compiled programs (pipeline.h);
// - the table that its random numbers come from, the sampler's cache;
// - its spectral tables, which turn colors into spectra and back;
// - the paths of its wavefront and their queues, of a fixed size;
// - a device film, in float32: the mean of the samples that it has rendered,
//   for each pixel of the data window and each render var of the product
//   (include/umbra/contract/film/film_layout.h).
//
// A batch. The host thread of the device takes sample passes from a counter
// that all devices share, a batch at a time
// (include/umbra/contract/pass/pass_counter.h). The host queues all of the
// batch at once, and then waits once:
//
//   host     queue the batch │ sleep ─────────────────────────────┐ wake
//   GPU        parameters ─▶ wave ─▶ wave ─▶ wave ─▶ counts back ─┘
//
// It can queue it all because the number of waves, and the samples in each,
// follow from the size of the batch alone. A wait in between would leave the
// GPU idle until the host had queued more.
//
// The film stays on the GPU from batch to batch. The host asks for a copy when
// it needs one
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "launch.h"
#include "learning.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// What a render product is rendered from, besides its frame parameters: the
// scene that the device holds, as addresses in the GPU's memory that a launch
// reads (launch.h).
struct Scene {
  // The camera model of the product's camera at the frame
  // (include/umbra/render/backend/camera/camera_rays.h).
  render::backend::camera::CameraModel camera;
  // The IAS, or 0 when the IAS is empty.
  OptixTraversableHandle top = 0;
  // The shape of each light, by light id, in the GPU's memory. Each shape
  // is a render::backend::light::LightShape.
  CUdeviceptr light_shapes = 0;
  // What the stages look up by id, as LaunchParams holds them: the colors
  // of the lights, the materials and boxes of the prototypes, the base
  // colors, the emitter of each instance and the table of emitters.
  CUdeviceptr light_colors = 0;
  CUdeviceptr prototype_materials = 0;
  CUdeviceptr prototype_boxes = 0;
  std::uint32_t prototype_count = 0;
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
  CUdeviceptr instance_emitters = 0;
  EmitterAddresses emitters;
  // The guiding field of the frame, as LaunchParams holds it, or 0 for none.
  CUdeviceptr field = 0;
};

// What the stream reads and writes as it runs a batch that Renderer queued:
// the parameters of its launches, and the counts it copies back. It lives
// until the host has waited for the batch.
struct QueuedBatch {
  std::array<LaunchParams, 1> params{};
  std::array<BatchTally, 1> tally{};
};

// What a GPU renders with. It keeps its pipeline, its sampler's cache, its
// spectral tables, its paths and its device film across render products.
// It grows the device film when a product needs more.
class Renderer {
 public:
  // Prepares the render of the product that `frame` describes, of `scene`.
  // At its first render, it makes the pipeline, uploads the sampler's cache
  // and the spectral tables, and allocates the paths. It lays out the
  // device film for the vars of `frame`.
  [[nodiscard]] Result<void> Prepare(
      const contract::product::FrameParameters& frame, const Scene& scene,
      OptixDeviceContext context, cudaStream_t stream);

  // Renders the passes of `batch` into the device film, and waits for it once.
  // The batch's samples run through the stages in waves (paths.h). The device
  // film holds the mean of `rendered` passes before the batch, and each wave
  // brings its samples into that mean. Gives the samples the batch dropped as
  // not finite, and the rays it traced. Fails when no product is prepared.
  [[nodiscard]] Result<RenderedBatch> RenderPasses(
      const contract::film::PassBatch& batch,
      base::quantity::PassCount rendered, cudaStream_t stream);

  // Traces the passes of `batch` as RenderPasses renders them into a device
  // film that holds no pass before, and keeps a light sample of each of the
  // first contract::pass::kMostSampledBounces bounces of each path
  // (learning.h). It copies the samples into `samples`, which has room for
  // LearningRoom of the batch's samples, and gives how many it kept, with the
  // batch's counts. Before the batch, it makes room in the GPU's memory for
  // the records and the samples, unless it has that room already. Fails when
  // no product is prepared, or when `samples` has too little room.
  [[nodiscard]] Result<LearnedBatch> Learn(
      const contract::film::PassBatch& batch,
      std::span<contract::pass::LightSample> samples, cudaStream_t stream);

  // Copies the device film into `film`, in host memory, plane after plane,
  // and waits for the copies. Fails when no product is prepared, or when
  // `film` is smaller than the device film.
  [[nodiscard]] Result<void> CopyFilm(std::span<float> film,
                                      cudaStream_t stream) const;

 private:
  // Makes the pipeline, uploads the sampler's cache and the spectral
  // tables, and allocates the paths, unless the renderer holds them
  // already.
  [[nodiscard]] Result<void> Initialize(OptixDeviceContext context,
                                        cudaStream_t stream);
  // The parameters of the launches of `frame`'s product, of `scene`, into
  // a device film of `layout`, before any batch.
  [[nodiscard]] LaunchParams ParamsOf(
      const contract::product::FrameParameters& frame, const Scene& scene,
      const contract::film::FilmLayout& layout) const;
  // Queues the batch's launches, as RenderPasses does, and the copy of its
  // counts into `queued`, without a wait. `queued` must live until the
  // stream has run the batch.
  [[nodiscard]] Result<void> QueueBatch(const contract::film::PassBatch& batch,
                                        base::quantity::PassCount rendered,
                                        QueuedBatch& queued,
                                        cudaStream_t stream);
  // Makes room for the records and the light samples of a learning render
  // of `total` samples, and points launch_ at them.
  [[nodiscard]] Result<void> PrepareLearning(std::uint64_t total);
  // Waits for the batch of `queued` to be traced, then copies the light
  // samples that it kept into `samples`, and waits again. Returns how many it
  // copied: those that the batch kept, up to the room that launch_ gives them.
  [[nodiscard]] Result<std::uint64_t> CopySamples(
      const QueuedBatch& queued, std::span<contract::pass::LightSample> samples,
      cudaStream_t stream);
  // Queues the launches of one wave of `samples` samples, over `pixels`
  // pixels, on `stream`.
  [[nodiscard]] Result<void> LaunchWave(std::uint32_t samples,
                                        std::uint64_t pixels,
                                        cudaStream_t stream) const;

  // The pipeline, made at the first render. It is empty before.
  std::optional<Pipeline> pipeline_;
  // The sampler's cache, uploaded at the first render
  // (include/umbra/render/backend/sampler/sampler.h). It is empty before.
  base::bridge::cuda::DeviceBuffer sampler_cache_;
  // The spectral tables, uploaded at the first render
  // (include/umbra/render/backend/spectrum/spectral_tables.h). They are empty
  // before.
  base::bridge::cuda::DeviceBuffer spectral_tables_;
  // The device film of the product prepared. launch_ holds its layout.
  base::bridge::cuda::DeviceBuffer film_;
  // The paths of the wavefront and their queues, every array of
  // kPathCapacity entries, allocated at the first render. launch_ holds
  // where each array lies.
  base::bridge::cuda::DeviceBuffer paths_;
  // The counts the stages share, a WaveControl, allocated at the first
  // render.
  base::bridge::cuda::DeviceBuffer control_;
  // The records of the paths of a learning render, how many each holds, and
  // its light samples (learning.h). Allocated at the first learning render,
  // they grow with a larger one, and stay empty in a run that learns
  // nothing.
  base::bridge::cuda::DeviceBuffer records_;
  base::bridge::cuda::DeviceBuffer recorded_;
  base::bridge::cuda::DeviceBuffer samples_;
  // The LaunchParams of the product prepared, and the GPU's copy of them.
  // The host writes launch_ before each batch, with the batch's passes.
  // Every launch of the batch reads params_.
  LaunchParams launch_{};
  base::bridge::cuda::DeviceBuffer params_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
