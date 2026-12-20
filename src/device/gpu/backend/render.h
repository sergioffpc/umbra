// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a render product with its path tracer. The GPU renders
// from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). It holds:
// - its pipeline;
// - its sampler's cache;
// - its spectral tables;
// - the paths of its wavefront and their queues, of a fixed size (paths.h);
// - a device film over the product's data window, in float32, for each
//   render var of the product.
// The device film holds the running mean of the samples the GPU has
// rendered. The GPU renders the sample passes that its host thread takes.
// Each batch runs over the whole data window, in waves of paths, and the
// host waits once, at its end. The GPU copies the device film into host
// memory when the host asks
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). See
// include/umbra/contract/film/film_layout.h for the film and its planes,
// include/umbra/contract/pass/pass_counter.h for sample passes, and pipeline.h
// for the launch.

#pragma once

#include <driver_types.h>
#include <optix_types.h>

#include <cstdint>
#include <optional>
#include <span>

#include "launch.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/render/backend/camera/camera_rays.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// What a render product is rendered from, besides its frame parameters. It
// is what the device holds, as the launch reads it.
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

  // Renders the passes of `batch` into the device film, and waits for it
  // once. The batch's samples run through the stages in waves (paths.h).
  // Each wave folds its samples of a pixel into the running mean of the
  // `rendered` passes the device film holds, and of the batch's passes
  // before the wave's. Gives the samples the batch dropped as not finite, and
  // the rays it traced. Fails when no product is prepared.
  [[nodiscard]] Result<RenderedBatch> RenderPasses(
      const contract::film::PassBatch& batch,
      base::quantity::PassCount rendered, cudaStream_t stream);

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
  // The LaunchParams of the product prepared, and the GPU's copy of them.
  // The host writes launch_ before each batch, with the batch's passes.
  // Every launch of the batch reads params_.
  LaunchParams launch_{};
  base::bridge::cuda::DeviceBuffer params_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
