// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a render product with the placeholder integrator, from
// its own memory (docs/adr/0013-devices-render-from-their-own-memory.md):
// its pipeline, its sampler's cache, and a film that covers the product's
// data window, in float32, for each of its render vars. It renders the tiles
// its host thread takes, a batch per launch, into the film, and copies each
// batch into the render buffers once it is rendered
// (docs/adr/0015-tiles-reach-the-render-buffers-as-they-finish.md). See
// include/umbra/device/film.h for the film and its planes,
// include/umbra/device/device.h for tiles, and pipeline.h for the launch.

#ifndef UMBRA_DEVICE_GPU_BACKEND_RENDER_H_
#define UMBRA_DEVICE_GPU_BACKEND_RENDER_H_

#include <driver_types.h>
#include <optix_types.h>

#include <optional>
#include <span>

#include "launch.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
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

  // Renders `tiles`, at most kTilesPerLaunch of them, into the film in one
  // launch of kTileSize × kTileSize × tiles.size() threads. Queued; the
  // copy that follows on the same stream waits for it. Fails when no
  // product is prepared or there are too many tiles.
  [[nodiscard]] Result<void> RenderTiles(
      std::span<const device::PixelWindow> tiles, cudaStream_t stream);

  // Copies `tiles` from the film into the render buffers of `frame`'s vars,
  // in host memory, and waits for the copies, so the tiles are in the
  // buffers when it returns. `frame` must be the product prepared.
  [[nodiscard]] Result<void> CopyTiles(
      const device::FrameParameters& frame,
      std::span<const device::PixelWindow> tiles, cudaStream_t stream) const;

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
  // The film's layout for the product prepared, and the film.
  device::FilmLayout layout_;
  ext::cuda::DeviceBuffer film_;
  // The tiles of a launch: room for kTilesPerLaunch.
  ext::cuda::DeviceBuffer tiles_;
  // The LaunchParams of the product prepared, which every launch of it
  // reads.
  ext::cuda::DeviceBuffer params_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_GPU_BACKEND_RENDER_H_
