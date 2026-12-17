// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a product's sample passes. See render.h for what the
// renderer keeps.
//
// 1. At the first render, make the pipeline. Upload the sampler's cache,
//    computed on the host, and the spectral tables. Allocate the count of
//    the samples dropped.
// 2. Prepare a product:
//    a. Lay out the device film for the product's vars.
//    b. Grow the device film and the parameters' buffer when they are too
//       small.
//    c. Fill the launch's parameters for the product.
// 3. Render a batch:
//    a. Write the parameters, with the batch's passes and the passes the
//       device film holds. Zero the count of the samples dropped.
//    b. Launch one thread per pixel of the data window.
//    c. Copy the count back, and wait for the launch and the copy.
// 4. Copy the device film. Copy each plane's rows into host memory, at the
//    same offsets, then wait for the copies.

#include "render.h"

#include <driver_types.h>
#include <optix_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "launch.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/image.h"
#include "umbra/ext/cuda/conversions.h"
#include "umbra/ext/cuda/owners.h"
#include "umbra/ext/cuda/runtime.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/spectral_tables.h"

namespace umbra::device::gpu::backend {

using ext::cuda::DeviceBuffer;

namespace {

// Makes `buffer` hold at least `bytes` bytes, and reallocates it when it
// holds fewer. Buffers only grow, so a smaller product allocates nothing.
// The buffer's contents are lost when it grows.
Result<void> Reserve(DeviceBuffer& buffer, std::size_t bytes) {
  if (buffer.size() >= bytes) {
    return {};
  }
  return DeviceBuffer::Allocate(bytes).transform(
      [&](DeviceBuffer allocated) { buffer = std::move(allocated); });
}

// Uploads `bytes` and waits for the upload, so that the host's copy can be
// freed. `what` names the bytes in the failure of the wait.
Result<DeviceBuffer> UploadWhole(std::span<const std::byte> bytes,
                                 std::string_view what, cudaStream_t stream) {
  return DeviceBuffer::Upload(bytes, stream)
      .and_then([&](DeviceBuffer uploaded) -> Result<DeviceBuffer> {
        return ext::cuda::Synchronize(stream, "cannot upload {}", what)
            .transform([&] { return std::move(uploaded); });
      });
}

// Uploads a sampler's cache, initialized on the host.
Result<DeviceBuffer> UploadSamplerCache(cudaStream_t stream) {
  std::vector<std::byte> cache(sampling::kSamplerCacheSize);
  sampling::InitializeSamplerCache(cache);
  return UploadWhole(cache, "the sampler's cache", stream);
}

// Uploads the spectral tables, initialized on the host.
Result<DeviceBuffer> UploadSpectralTables(cudaStream_t stream) {
  std::vector<spectrum::SpectralTables> tables(1);
  spectrum::InitializeSpectralTables(tables.front());
  return UploadWhole(std::as_bytes(std::span(tables)), "the spectral tables",
                     stream);
}

// Copies `plane` of the device film that `launch` renders into `film`, in
// host memory, at the same offset, on `stream`. It copies the data window's
// rows. Each row holds the window's width times the plane's channels
// floats. The rows are contiguous on both sides.
Result<void> CopyPlane(const device::FilmPlane& plane,
                       const LaunchParams& launch, std::span<float> film,
                       cudaStream_t stream) {
  const device::PixelWindow& window = launch.window;
  if (window.IsEmpty()) {
    return {};
  }
  const std::size_t row_bytes =
      static_cast<std::size_t>(window.width()) * plane.channels * sizeof(float);
  return ext::cuda::Copy2DAsync(
      {
          .to = film.subspan(plane.offset).data(),
          .to_pitch = row_bytes,
          .from = ext::cuda::PointerOf(launch.film +
                                       (plane.offset * sizeof(float))),
          .from_pitch = row_bytes,
          .row_bytes = row_bytes,
          .rows = static_cast<std::size_t>(window.height()),
          .kind = cudaMemcpyDeviceToHost,
      },
      stream, "cannot copy a film's plane into host memory");
}

// Copies `count`, a count in the GPU's memory, into `into` on `stream`.
Result<void> CopyCount(const DeviceBuffer& count,
                       std::array<std::uint64_t, 1>& into,
                       cudaStream_t stream) {
  return ext::cuda::Copy2DAsync(
      {
          .to = into.data(),
          .to_pitch = sizeof(into),
          .from = ext::cuda::PointerOf(count.address()),
          .from_pitch = sizeof(into),
          .row_bytes = sizeof(into),
          .rows = 1,
          .kind = cudaMemcpyDeviceToHost,
      },
      stream, "cannot copy the count of the samples dropped");
}

}  // namespace

Result<void> Renderer::Initialize(OptixDeviceContext context,
                                  cudaStream_t stream) {
  if (!pipeline_.has_value()) {
    auto made = Pipeline::Create(context, stream);
    if (!made.has_value()) {
      return std::unexpected(made.error());
    }
    pipeline_.emplace(*std::move(made));
  }
  if (sampler_cache_.size() == 0) {
    auto uploaded = UploadSamplerCache(stream);
    if (!uploaded.has_value()) {
      return std::unexpected(uploaded.error());
    }
    sampler_cache_ = *std::move(uploaded);
  }
  if (spectral_tables_.size() == 0) {
    auto uploaded = UploadSpectralTables(stream);
    if (!uploaded.has_value()) {
      return std::unexpected(uploaded.error());
    }
    spectral_tables_ = *std::move(uploaded);
  }
  if (dropped_.size() == 0) {
    auto allocated = DeviceBuffer::Allocate(sizeof(std::uint64_t));
    if (!allocated.has_value()) {
      return std::unexpected(allocated.error());
    }
    dropped_ = *std::move(allocated);
  }
  return {};
}

Result<void> Renderer::Prepare(const device::FrameParameters& frame,
                               const Scene& scene, OptixDeviceContext context,
                               cudaStream_t stream) {
  if (auto initialized = Initialize(context, stream);
      !initialized.has_value()) {
    return initialized;
  }
  const std::optional<device::FilmLayout> layout = device::PlanFilm(frame);
  if (!layout.has_value()) {
    return std::unexpected(std::format("a GPU renders at most {} vars, not {}",
                                       device::kMaxFilmPlanes,
                                       frame.vars.size()));
  }
  return Reserve(film_, layout->floats * sizeof(float))
      .and_then([&] { return Reserve(params_, sizeof(LaunchParams)); })
      .transform([&] {
        launch_ = {
            .camera = scene.camera,
            .top = scene.top,
            .sampler_cache = sampler_cache_.address(),
            .spectral_tables = spectral_tables_.address(),
            .light_shapes = scene.light_shapes,
            .light_colors = scene.light_colors,
            .prototype_materials = scene.prototype_materials,
            .prototype_count = scene.prototype_count,
            .base_colors = scene.base_colors,
            .base_color_count = scene.base_color_count,
            .film = film_.address(),
            .layout = *layout,
            .window = frame.image.window,
            .frame = frame.number,
            .passes = {},
            .rendered = 0,
            .dropped = dropped_.address(),
        };
      });
}

Result<std::uint64_t> Renderer::RenderPasses(const device::PassBatch& batch,
                                             std::uint32_t rendered,
                                             cudaStream_t stream) {
  if (!pipeline_.has_value()) {
    return std::unexpected(
        std::string("cannot render passes: no product is prepared"));
  }
  const device::PixelWindow& window = launch_.window;
  if (batch.IsEmpty() || window.IsEmpty()) {
    return 0;
  }
  launch_.passes = batch;
  launch_.rendered = rendered;
  const std::array params = {launch_};
  // The stream runs the writes and the copy in order. Both arrays live until
  // it has run them.
  std::array<std::uint64_t, 1> dropped{};
  return params_.Write(std::as_bytes(std::span(params)), 0, stream)
      .and_then([&] {
        return dropped_.Write(std::as_bytes(std::span(dropped)), 0, stream);
      })
      .and_then([&] {
        return pipeline_->Launch(
            params_.address(), static_cast<std::uint32_t>(window.width()),
            static_cast<std::uint32_t>(window.height()), 1, stream);
      })
      .and_then([&] { return CopyCount(dropped_, dropped, stream); })
      .and_then([&] {
        return ext::cuda::Synchronize(stream, "cannot render the passes");
      })
      .transform([&] { return dropped.front(); });
}

Result<void> Renderer::CopyFilm(std::span<float> film,
                                cudaStream_t stream) const {
  if (!pipeline_.has_value() || film.size() < launch_.layout.floats) {
    return std::unexpected(
        std::format("cannot copy a film of {} floats into {}",
                    launch_.layout.floats, film.size()));
  }
  if (auto copied =
          CopyPlane(device::FilmLayout::CountPlane(), launch_, film, stream);
      !copied.has_value()) {
    return copied;
  }
  for (const device::FilmPlane& plane : launch_.layout.Planes()) {
    if (auto copied = CopyPlane(plane, launch_, film, stream);
        !copied.has_value()) {
      return copied;
    }
  }
  return ext::cuda::Synchronize(stream,
                                "cannot copy the film into host memory");
}

}  // namespace umbra::device::gpu::backend
