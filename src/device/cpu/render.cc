// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders the sample passes of a product. See
// src/device/cpu/render.h for what it renders and the placeholder
// integrator.
//
// How:
//
// 1. PrepareFilm, on the arena, initializes the sampler's cache at the
//    first render and grows the film when the product needs more floats,
//    each first touched, so placed, on the node, and logs where it lies.
// 2. RenderBatches takes batches of kPassesPerBatch passes from the
//    counter; within a batch, oneTBB renders the data window's rows in
//    parallel on the arena's threads.
// 3. For each pixel of a row, the placeholder pixel generates the camera
//    rays of the batch's samples, traces each to its first hit, looks up
//    the base color of what it meets and averages them, and the average is
//    taken into each var's plane of the film as a running mean over the
//    passes the device has rendered.
// 4. The film and the ranges of the passes it holds are copied into the
//    host's film as device::FilmHandOff decides: after every batch when a
//    display asks for it, after the batch that follows a copy request of a
//    checkpoint, and once after the last batch when no copy holds it yet.

#include "render.h"

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/memory_policy.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/image.h"
#include "umbra/device/sampler.h"

namespace umbra::device::cpu::internal {
namespace {

// The first hit of `ray` in what `device` traces: its distance in meters,
// since a camera ray's direction is of unit length, its normal in world
// space and the base color of what it meets; FirstHit's no-hit value on a
// miss.
device::FirstHit TraceFirstHit(const CpuDevice& device,
                               const device::CameraRay& ray)
    [[clang::nonblocking]] {
  const std::optional<Hit> hit = device.Intersect({
      .origin = ray.origin,
      .direction = ray.direction,
      .time = ray.time,
      .t_min = ray.t_min,
      .t_max = ray.t_max,
  });
  if (!hit.has_value()) {
    return {};
  }
  return {
      .distance = hit->distance,
      .normal = hit->normal,
      .base_color = device.BaseColorOf(*hit),
  };
}

// What every row of a batch reads as it renders.
struct BatchJob {
  // The device whose BVHs the camera rays are traced against.
  const CpuDevice* device;
  // The camera, the sampler's cache and the batch's passes.
  device::PixelSampling sampling;
  // The passes the film holds before the batch, and the batch's.
  device::PassCounts counts;
  // The product's data window, which the film covers.
  device::PixelWindow window;
  // Where each var's plane lies in `film`.
  const device::FilmLayout* layout;
  // The planes.
  std::span<float> film;
};

// Renders the batch's samples of every pixel of `row` of the data window,
// and takes each pixel's mean of them into the film.
void RenderRow(const BatchJob& job, std::int32_t row) [[clang::nonblocking]] {
  const auto trace =
      [&job](const device::CameraRay& ray)
          [[clang::nonblocking]] { return TraceFirstHit(*job.device, ray); };
  for (std::int32_t column = job.window.x_min; column < job.window.x_end;
       ++column) {
    device::AccumulatePixel(
        device::PlaceholderPixel(job.sampling, column, row, trace), job.counts,
        device::PixelIndex(job.window, column, row), *job.layout, job.film);
  }
}

// Copies the film of `target` into the span it is given.
auto CopyOf(const FilmTarget& target) {
  return [&target](std::span<float> into) {
    std::ranges::copy(target.film.first(into.size()), into.begin());
    return std::expected<void, core::Error>();
  };
}

// Logs, at debug level, the NUMA node of `what`, which `device` allocated
// and touched at `address`.
void LogNode(std::string_view device, std::string_view what,
             const void* address) {
  if (!core::IsLogEnabled(core::LogComponent::kDevice,
                          core::LogLevel::kDebug)) {
    return;
  }
  const auto node = core::NodeOfPage(address);
  UMBRA_LOG_DEBUG(kDevice, "{}: {} on NUMA node {}", device, what,
                  node.has_value()
                      ? std::format("{}", *node)
                      : std::format("unknown ({})", node.error().message()));
}

}  // namespace

void PrepareFilm(Film& film, const device::FilmLayout& layout,
                 std::string_view name) {
  if (film.sampler_cache.empty()) {
    film.sampler_cache.resize(device::kSamplerCacheSize);
    device::InitializeSamplerCache(film.sampler_cache);
    LogNode(name, "sampler cache", film.sampler_cache.data());
  }
  if (film.planes.size() < layout.floats) {
    film.planes = std::vector<float>(layout.floats);
    LogNode(name, "film", film.planes.data());
  }
}

std::expected<void, core::Error> RenderBatches(
    const RenderInputs& inputs, const device::FrameParameters& frame,
    const BatchSource& passes, device::HostFilm& host,
    const FilmTarget& target) {
  device::FilmHandOff hand_off(frame, host);
  const auto copy = CopyOf(target);
  auto result = passes.counter->ForEachBatch(
      kPassesPerBatch, *passes.log,
      [&](const device::PassBatch& batch) -> std::expected<void, core::Error> {
        const BatchJob job{
            .device = inputs.device,
            .sampling =
                {
                    .camera = inputs.camera,
                    .sampler_cache = inputs.sampler_cache,
                    .passes = batch,
                },
            .counts = {.before = hand_off.passes(), .batch = batch.size()},
            .window = frame.image.window,
            .layout = target.layout,
            .film = target.film,
        };
        tbb::parallel_for(job.window.y_min, job.window.y_end,
                          [&job](std::int32_t row)
                              [[clang::nonblocking]] { RenderRow(job, row); });
        return hand_off.AfterBatch(batch, target.layout->floats, copy);
      });
  if (!result.has_value()) {
    return result;
  }
  return hand_off.AtTheEnd(target.layout->floats, copy);
}

}  // namespace umbra::device::cpu::internal
