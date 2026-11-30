// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a render product with the placeholder integrator, from
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md):
// its pipeline, its sampler's cache, and a film that covers the product's
// data window, in float32, for each of its render vars, which holds the
// running mean of the samples it has rendered. It renders the sample passes
// its host thread takes, a batch per launch over the whole data window, and
// copies the film into host memory when the host asks
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). See
// include/umbra/device/film.h for the film and its planes,
// include/umbra/device/device.h for sample passes, and pipeline.h for the
// launch.

#ifndef UMBRA_DEVICE_GPU_BACKEND_RENDER_H_
#define UMBRA_DEVICE_GPU_BACKEND_RENDER_H_

#include <driver_types.h>
#include <optix_types.h>

#include <cstdint>
#include <optional>
#include <span>

#include "launch.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/ext/cuda/owners.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// What a render product is rendered from, besides its frame parameters:
// what the device holds, as the launch reads it.
struct Scene {
  // The camera model of the product's camera at the frame
  // (include/umbra/device/camera_rays.h).
  device::CameraModel camera;
  // The IAS; 0 when it is empty.
  OptixTraversableHandle top = 0;
  // The shape of each light, by light id, in the GPU's memory: a
  // device::LightShape each.
  CUdeviceptr light_shapes = 0;
  // The colors of the lights, the materials of the prototypes and the base
  // colors of the materials, as LaunchParams holds them.
  CUdeviceptr light_colors = 0;
  CUdeviceptr prototype_materials = 0;
  std::uint32_t prototype_count = 0;
  CUdeviceptr base_colors = 0;
  std::uint32_t base_color_count = 0;
  // The tables of the lights, as LaunchParams holds them.
  CUdeviceptr light_emissions = 0;
  std::uint32_t light_emission_count = 0;
  CUdeviceptr light_instances = 0;
  std::uint32_t light_instance_count = 0;
  CUdeviceptr light_keys = 0;
  std::uint32_t light_key_count = 0;
};

// What a GPU renders with. It keeps its pipeline, its sampler's cache and its
// film across render products, and grows the film when a product needs more.
class Renderer {
 public:
  // Prepares the render of the product `frame` describes, of `scene`: makes
  // the pipeline and uploads the sampler's cache, at its first render, and
  // lays out the film for `frame`'s vars.
  [[nodiscard]] Result<void> Prepare(const device::FrameParameters& frame,
                                     const Scene& scene,
                                     OptixDeviceContext context,
                                     cudaStream_t stream);

  // Renders the passes of `batch` into the film in one launch of one thread
  // per pixel of the data window, each taking its mean of them into its
  // running mean of the `rendered` passes the film holds, and waits for
  // it. Fails when no product is prepared.
  [[nodiscard]] Result<void> RenderPasses(const device::PassBatch& batch,
                                          std::uint64_t rendered,
                                          cudaStream_t stream);

  // Copies the film into `film`, in host memory, plane after plane, and
  // waits for the copies. Fails when no product is prepared or `film` is
  // smaller than the film.
  [[nodiscard]] Result<void> CopyFilm(std::span<float> film,
                                      cudaStream_t stream) const;

 private:
  // Makes the pipeline and uploads the sampler's cache, unless it holds
  // them.
  [[nodiscard]] Result<void> Initialize(OptixDeviceContext context,
                                        cudaStream_t stream);

  // The pipeline, made at the first render; none before.
  std::optional<Pipeline> pipeline_;
  // The sampler's cache, uploaded at the first render
  // (include/umbra/device/sampler.h); empty before.
  ext::cuda::DeviceBuffer sampler_cache_;
  // The film of the product prepared, whose layout launch_ holds.
  ext::cuda::DeviceBuffer film_;
  // The LaunchParams of the product prepared, as the host writes them
  // before each launch, with the batch's passes; and the GPU's copy of
  // them, which the launch reads.
  LaunchParams launch_{};
  ext::cuda::DeviceBuffer params_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_RENDER_H_
