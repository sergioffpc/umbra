// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a render product with the placeholder integrator. The
// GPU renders from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). It holds:
// - its pipeline;
// - its sampler's cache;
// - its spectral tables;
// - a device film over the product's data window, in float32, for each
//   render var of the product.
// The device film holds the running mean of the samples the GPU has
// rendered. The GPU renders the sample passes that its host thread takes.
// Each launch renders one batch over the whole data window. The GPU copies
// the device film into host memory when the host asks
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
  // The colors of the lights, the materials of the prototypes and the base
  // colors of the materials, as LaunchParams holds them.
  CUdeviceptr light_colors = 0;
  CUdeviceptr prototype_materials = 0;
  std::uint32_t prototype_count = 0;
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
};

// What a GPU renders with. It keeps its pipeline, its sampler's cache, its
// spectral tables and its device film across render products. It grows the
// device film when a product needs more.
class Renderer {
 public:
  // Prepares the render of the product that `frame` describes, of `scene`.
  // At its first render, it makes the pipeline and uploads the sampler's
  // cache and the spectral tables. It lays out the device film for the vars
  // of `frame`.
  [[nodiscard]] Result<void> Prepare(
      const contract::product::FrameParameters& frame, const Scene& scene,
      OptixDeviceContext context, cudaStream_t stream);

  // Renders the passes of `batch` into the device film, and waits for the
  // launch. The launch runs one thread per pixel of the data window. Each
  // thread takes the mean of the samples its pixel kept over the batch. It
  // folds that mean into the running mean of the `rendered` passes the
  // device film holds. Gives the samples the launch dropped as not finite.
  // Fails when no product is prepared.
  [[nodiscard]] Result<std::uint64_t> RenderPasses(
      const contract::film::PassBatch& batch,
      base::quantity::PassCount rendered, cudaStream_t stream);

  // Copies the device film into `film`, in host memory, plane after plane,
  // and waits for the copies. Fails when no product is prepared, or when
  // `film` is smaller than the device film.
  [[nodiscard]] Result<void> CopyFilm(std::span<float> film,
                                      cudaStream_t stream) const;

 private:
  // Makes the pipeline and uploads the sampler's cache and the spectral
  // tables, unless the renderer holds them already.
  [[nodiscard]] Result<void> Initialize(OptixDeviceContext context,
                                        cudaStream_t stream);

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
  // The count of the samples a launch drops, an unsigned long long,
  // allocated at the first render.
  base::bridge::cuda::DeviceBuffer dropped_;
  // The LaunchParams of the product prepared, and the GPU's copy of them.
  // The host writes launch_ before each launch, with the batch's passes.
  // The launch reads params_.
  LaunchParams launch_{};
  base::bridge::cuda::DeviceBuffer params_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
