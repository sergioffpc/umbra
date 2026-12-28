// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU renders a product's sample passes. See render.h for what the
// renderer keeps, and paths.h for the stages of a wave.
//
// 1. At the first render, make the pipeline. Upload the sampler's cache, which
//    the host computes, and the spectral tables. Allocate the paths and their
//    queues, and the counts the stages share.
// 2. Prepare a product:
//    a. Lay out the device film for the product's vars.
//    b. Grow the device film and the parameters' buffer when they are too
//       small.
//    c. Fill the launch's parameters for the product.
// 3. Render a batch:
//    a. Write the parameters, with the batch's passes and the count of passes
//       that the device film holds. Zero the counts the stages share.
//    b. Queue the launches of each wave: the wave and the camera rays, then
//       kWavefrontBounces times intersect, shade and shadow, then the finish
//       and the gather. That is 2 + 8 · 3 + 2 = 28 launches. The host knows
//       each wave's samples from the batch alone (WaveSamples), so it waits for
//       none.
//    c. Copy the batch's counts back, the samples dropped and the rays traced.
//       Then wait, once.
// 4. Copy the device film. Copy each plane's rows into host memory, at the same
//    offsets, then wait for the copies.
// 5. Trace a batch of a learning phase (learning.h): grow the records of the
//    paths and the output of their samples when they are too small, render
//    the batch as in 3, with the records' addresses in the parameters, then
//    copy the samples that the batch kept into host memory, and wait, once.

#include "render.h"

#include <driver_types.h>
#include <optix_types.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "accounts.h"
#include "launch.h"
#include "learning.h"
#include "paths.h"
#include "pipeline.h"
#include "support.h"
#include "umbra/base/bridge/cuda/conversions.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/render/backend/integrator/light_samples.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;
namespace integrator = render::backend::integrator;
namespace spectrum = render::backend::spectrum;

namespace {

// Makes `buffer` hold at least `size`, and reallocates it in `account` when
// it holds less. Buffers only grow, so a smaller product allocates nothing.
// The buffer's contents are lost when it grows.
Result<void> Reserve(DeviceBuffer& buffer, base::quantity::Bytes size,
                     base::bridge::cuda::BufferAccount account) {
  if (buffer.size() >= size) {
    return {};
  }
  return DeviceBuffer::Allocate(size, account)
      .transform(
          [&](DeviceBuffer allocated) { buffer = std::move(allocated); });
}

// Uploads `bytes` and waits for the upload, so that the host's copy can be
// freed. `what` names the bytes in the failure of the wait. The bytes are
// tables of the film's samples, and count with the films.
Result<DeviceBuffer> UploadWhole(std::span<const std::byte> bytes,
                                 std::string_view what, cudaStream_t stream) {
  return DeviceBuffer::Upload(
             bytes, AccountOf(contract::metric::MemoryKind::kFilms), stream)
      .and_then([&](DeviceBuffer uploaded) -> Result<DeviceBuffer> {
        return base::bridge::cuda::Synchronize(stream, "cannot upload {}", what)
            .transform([&] { return std::move(uploaded); });
      });
}

// Uploads a sampler's cache, initialized on the host.
Result<DeviceBuffer> UploadSamplerCache(cudaStream_t stream) {
  std::vector<std::byte> cache(render::backend::sampler::kSamplerCacheSize);
  render::backend::sampler::InitializeSamplerCache(cache);
  return UploadWhole(cache, "the sampler's cache", stream);
}

// Uploads the spectral tables, initialized on the host.
Result<DeviceBuffer> UploadSpectralTables(cudaStream_t stream) {
  std::vector<render::backend::spectrum::SpectralTables> tables(1);
  render::backend::spectrum::InitializeSpectralTables(tables.front());
  return UploadWhole(std::as_bytes(std::span(tables)), "the spectral tables",
                     stream);
}

// Copies `plane` of the device film that `launch` renders into `film`, in
// host memory, at the same offset, on `stream`. It copies the data window's
// rows. Each row holds the window's width times the plane's channels
// floats. The rows are contiguous on both sides.
Result<void> CopyPlane(const contract::film::FilmPlane& plane,
                       const LaunchParams& launch, std::span<float> film,
                       cudaStream_t stream) {
  const contract::product::PixelWindow& window = launch.window;
  if (window.IsEmpty()) {
    return {};
  }
  const base::quantity::Bytes row_bytes = base::quantity::BytesOf<float>(
      static_cast<std::uint64_t>(window.width()) * plane.channels.Value());
  const std::size_t offset = plane.offset.Position();
  return base::bridge::cuda::Copy2DAsync(
      {
          .to = film.subspan(offset).data(),
          .to_pitch = row_bytes,
          .from = base::bridge::cuda::PointerOf(launch.film +
                                                (offset * sizeof(float))),
          .from_pitch = row_bytes,
          .row_bytes = row_bytes,
          .rows = static_cast<std::size_t>(window.height()),
          .kind = cudaMemcpyDeviceToHost,
      },
      stream, "cannot copy a film's plane into host memory");
}

// The bytes of an array of kPathCapacity values of T.
template <typename T>
constexpr std::uint64_t kArrayBytes = std::uint64_t{kPathCapacity} * sizeof(T);

// Where each array of the paths lies in `paths`, one after another. Each
// array's bytes are a multiple of kPathCapacity, so each array starts as
// aligned as any value needs.
PathArrays LayOutPaths(const DeviceBuffer& paths, const DeviceBuffer& control) {
  CUdeviceptr next = paths.address();
  const auto take = [&next]<typename T>(std::type_identity<T> /*type*/) {
    T* const array = static_cast<T*>(base::bridge::cuda::PointerOf(next));
    next += kArrayBytes<T>;
    return array;
  };
  using integrator::FirstSurface;
  using integrator::Scattering;
  using spectrum::PathWavelengths;
  using spectrum::SampledSpectrum;
  return {
      .samplers = take(std::type_identity<render::backend::sampler::Sampler>()),
      .rays = take(std::type_identity<PathRay>()),
      .wavelengths = take(std::type_identity<PathWavelengths>()),
      .light = take(std::type_identity<SampledSpectrum>()),
      .first = take(std::type_identity<FirstSurface>()),
      .throughputs = take(std::type_identity<SampledSpectrum>()),
      .scatterings = take(std::type_identity<Scattering>()),
      .hits = take(std::type_identity<PathHit>()),
      .pending = take(std::type_identity<PendingLight>()),
      .going =
          {
              take(std::type_identity<std::uint32_t>()),
              take(std::type_identity<std::uint32_t>()),
          },
      .hit_queue = take(std::type_identity<std::uint32_t>()),
      .shadow_queue = take(std::type_identity<std::uint32_t>()),
      .control = static_cast<WaveControl*>(
          base::bridge::cuda::PointerOf(control.address())),
  };
}

// Allocates `buffer` of `size` in the paths' account, unless it holds memory
// already.
Result<void> AllocateOnce(DeviceBuffer& buffer, base::quantity::Bytes size) {
  if (buffer.size() != base::quantity::Bytes()) {
    return {};
  }
  return DeviceBuffer::Allocate(size,
                                AccountOf(contract::metric::MemoryKind::kPaths))
      .transform(
          [&](DeviceBuffer allocated) { buffer = std::move(allocated); });
}

// Gives the typed counts of `tally`. The GPU's stages count them raw.
RenderedBatch TypedCounts(const BatchTally& tally) {
  return {
      .dropped = base::quantity::SampleTotal(tally.dropped),
      .rays =
          {
              .camera = contract::pass::RayCount(tally.camera_rays),
              .bounce = contract::pass::RayCount(tally.bounce_rays),
              .shadow = contract::pass::RayCount(tally.shadow_rays),
          },
  };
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
  if (sampler_cache_.size() == base::quantity::Bytes()) {
    auto uploaded = UploadSamplerCache(stream);
    if (!uploaded.has_value()) {
      return std::unexpected(uploaded.error());
    }
    sampler_cache_ = *std::move(uploaded);
  }
  if (spectral_tables_.size() == base::quantity::Bytes()) {
    auto uploaded = UploadSpectralTables(stream);
    if (!uploaded.has_value()) {
      return std::unexpected(uploaded.error());
    }
    spectral_tables_ = *std::move(uploaded);
  }
  return AllocateOnce(paths_, base::quantity::Bytes(kPathCapacity * kPathBytes))
      .and_then([&] {
        return AllocateOnce(control_, base::quantity::BytesOf<WaveControl>(1));
      });
}

Result<void> Renderer::Prepare(const contract::product::FrameParameters& frame,
                               const Scene& scene, OptixDeviceContext context,
                               cudaStream_t stream) {
  if (auto initialized = Initialize(context, stream);
      !initialized.has_value()) {
    return initialized;
  }
  const std::optional<contract::film::FilmLayout> layout =
      contract::film::PlanFilm(frame);
  if (!layout.has_value()) {
    return std::unexpected(std::format("a GPU renders at most {} vars, not {}",
                                       contract::film::kMaxFilmPlanes,
                                       frame.vars.size()));
  }
  using enum contract::metric::MemoryKind;
  return Reserve(film_, base::quantity::BytesOf<float>(layout->floats.Value()),
                 AccountOf(kFilms))
      .and_then([&] {
        return Reserve(params_, base::quantity::BytesOf<LaunchParams>(1),
                       AccountOf(kPaths));
      })
      .transform([&] { launch_ = ParamsOf(frame, scene, *layout); });
}

LaunchParams Renderer::ParamsOf(
    const contract::product::FrameParameters& frame, const Scene& scene,
    const contract::film::FilmLayout& layout) const {
  return {
      .camera = scene.camera,
      .top = scene.top,
      .sampler_cache = sampler_cache_.address(),
      .spectral_tables = spectral_tables_.address(),
      .light_shapes = scene.light_shapes,
      .light_colors = scene.light_colors,
      .prototype_materials = scene.prototype_materials,
      .prototype_boxes = scene.prototype_boxes,
      .prototype_count = scene.prototype_count,
      .base_colors = scene.base_colors,
      .base_color_count = scene.base_color_count,
      .instance_emitters = scene.instance_emitters,
      .emitters = scene.emitters,
      .field = scene.field,
      .film = film_.address(),
      .layout = layout,
      .window = frame.image.window,
      .frame = frame.number,
      .passes = {},
      .rendered = {},
      .paths = LayOutPaths(paths_, control_),
      .learning = {},
  };
}

Result<void> Renderer::LaunchWave(std::uint32_t samples, std::uint64_t pixels,
                                  cudaStream_t stream) const {
  const auto launch = [&](Stage stage, std::uint32_t width) {
    return pipeline_->Launch(stage, params_.address(), width, 1, stream);
  };
  Result<void> launched = launch(Stage::kWave, 1).and_then([&] {
    return launch(Stage::kCamera, samples);
  });
  for (std::uint32_t bounce = 0; bounce < kWavefrontBounces; ++bounce) {
    launched =
        launched.and_then([&] { return launch(Stage::kIntersect, samples); })
            .and_then([&] { return launch(Stage::kShade, samples); })
            .and_then([&] { return launch(Stage::kShadow, samples); });
  }
  const auto leads =
      static_cast<std::uint32_t>(std::min<std::uint64_t>(samples, pixels));
  return launched.and_then([&] { return launch(Stage::kFinish, samples); })
      .and_then([&] { return launch(Stage::kGather, leads); });
}

Result<void> Renderer::QueueBatch(const contract::film::PassBatch& batch,
                                  base::quantity::PassCount rendered,
                                  QueuedBatch& queued_batch,
                                  cudaStream_t stream) {
  const contract::product::PixelWindow& window = launch_.window;
  launch_.passes = batch;
  launch_.rendered = rendered;
  queued_batch.params = {launch_};
  const auto pixels = static_cast<std::uint64_t>(window.width()) *
                      static_cast<std::uint64_t>(window.height());
  const std::uint64_t total = pixels * batch.size().Value();
  // Everything below only joins the stream's queue, which runs it in order.
  // The copies read the parameters and write the tally of `queued_batch`
  // when their turn comes. So it lives until the caller's wait.
  Result<void> queued =
      params_.Write(std::as_bytes(std::span(queued_batch.params)), {}, stream)
          .and_then([&] { return control_.Zero(stream); });
  for (std::uint64_t first = 0; queued.has_value() && first < total;) {
    const std::uint32_t samples = WaveSamples(first, pixels, total);
    queued = LaunchWave(samples, pixels, stream);
    first += samples;
  }
  return queued.and_then([&] {
    return control_.Read(std::as_writable_bytes(std::span(queued_batch.tally)),
                         base::quantity::Bytes(offsetof(WaveControl, tally)),
                         stream);
  });
}

Result<RenderedBatch> Renderer::RenderPasses(
    const contract::film::PassBatch& batch, base::quantity::PassCount rendered,
    cudaStream_t stream) {
  if (!pipeline_.has_value()) {
    return std::unexpected(
        std::string("cannot render passes: no product is prepared"));
  }
  if (batch.IsEmpty() || launch_.window.IsEmpty()) {
    return RenderedBatch();
  }
  // A render of an image keeps no light sample.
  launch_.learning = {};
  QueuedBatch queued;
  return QueueBatch(batch, rendered, queued, stream)
      .and_then([&] {
        return base::bridge::cuda::Synchronize(stream,
                                               "cannot render the passes");
      })
      .transform([&] { return TypedCounts(queued.tally.front()); });
}

Result<void> Renderer::PrepareLearning(std::uint64_t total) {
  using render::backend::integrator::BounceRecord;
  const std::uint64_t paths = LearningPaths(total);
  const std::uint64_t room = LearningRoom(total);
  const base::bridge::cuda::BufferAccount account =
      AccountOf(contract::metric::MemoryKind::kPaths);
  return Reserve(records_,
                 base::quantity::BytesOf<BounceRecord>(
                     paths * contract::pass::kMostSampledBounces),
                 account)
      .and_then([&] {
        return Reserve(recorded_, base::quantity::BytesOf<std::uint32_t>(paths),
                       account);
      })
      .and_then([&] {
        return Reserve(
            samples_,
            base::quantity::BytesOf<contract::pass::LightSample>(room),
            account);
      })
      .transform([&] {
        launch_.learning = {
            .records = static_cast<BounceRecord*>(
                base::bridge::cuda::PointerOf(records_.address())),
            .recorded = static_cast<std::uint32_t*>(
                base::bridge::cuda::PointerOf(recorded_.address())),
            .samples = static_cast<contract::pass::LightSample*>(
                base::bridge::cuda::PointerOf(samples_.address())),
            .room = room,
        };
      });
}

Result<LearnedBatch> Renderer::Learn(
    const contract::film::PassBatch& batch,
    std::span<contract::pass::LightSample> samples, cudaStream_t stream) {
  if (!pipeline_.has_value()) {
    return std::unexpected(std::string("cannot learn: no product is prepared"));
  }
  const contract::product::PixelWindow& window = launch_.window;
  if (batch.IsEmpty() || window.IsEmpty()) {
    return LearnedBatch();
  }
  const std::uint64_t total = static_cast<std::uint64_t>(window.width()) *
                              static_cast<std::uint64_t>(window.height()) *
                              batch.size().Value();
  if (samples.size() < LearningRoom(total)) {
    return std::unexpected(
        std::format("cannot keep {} light samples in room for {}",
                    LearningRoom(total), samples.size()));
  }
  QueuedBatch queued;
  Result<std::uint64_t> kept =
      PrepareLearning(total)
          .and_then([&] {
            return QueueBatch(batch, base::quantity::PassCount(), queued,
                              stream);
          })
          .and_then([&] { return CopySamples(queued, samples, stream); });
  // The products rendered next keep no light sample.
  launch_.learning = {};
  return kept.transform([&](std::uint64_t count) {
    return LearnedBatch{
        .rendered = TypedCounts(queued.tally.front()),
        .kept = contract::pass::LightSampleCount(count),
    };
  });
}

Result<std::uint64_t> Renderer::CopySamples(
    const QueuedBatch& queued, std::span<contract::pass::LightSample> samples,
    cudaStream_t stream) {
  // The samples that stage 7 kept, once the batch is traced. It asserts that
  // they fit in the room it has.
  std::uint64_t kept = 0;
  return base::bridge::cuda::Synchronize(
             stream, "cannot trace the passes of a learning phase")
      .and_then([&] {
        kept = queued.tally.front().light_samples;
        UMBRA_ASSERT(kept <= launch_.learning.room,
                     "stage 7 keeps no sample past the room of the batch");
        return samples_.Read(std::as_writable_bytes(
                                 samples.first(static_cast<std::size_t>(kept))),
                             {}, stream);
      })
      .and_then([&] {
        return base::bridge::cuda::Synchronize(
            stream, "cannot copy the light samples into host memory");
      })
      .transform([&] { return kept; });
}

Result<void> Renderer::CopyFilm(std::span<float> film,
                                cudaStream_t stream) const {
  if (!pipeline_.has_value() || film.size() < launch_.layout.floats.Value()) {
    return std::unexpected(
        std::format("cannot copy a film of {} floats into {}",
                    launch_.layout.floats.Value(), film.size()));
  }
  if (auto copied = CopyPlane(contract::film::FilmLayout::CountPlane(), launch_,
                              film, stream);
      !copied.has_value()) {
    return copied;
  }
  for (const contract::film::FilmPlane& plane : launch_.layout.Planes()) {
    if (auto copied = CopyPlane(plane, launch_, film, stream);
        !copied.has_value()) {
      return copied;
    }
  }
  return base::bridge::cuda::Synchronize(
      stream, "cannot copy the film into host memory");
}

}  // namespace umbra::device::gpu::backend
