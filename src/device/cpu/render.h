// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a CPU device renders a render product: its film and sampler's cache,
// in its node's memory, the batches of sample passes it takes from the
// counter every device shares, and the hand-off of its film to the host
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
//
// The integrator is a placeholder: each sample of a pixel is one camera
// ray, traced to its first hit and lit there by one shadow ray per
// instance of each light (include/umbra/device/direct_light.h), and each
// batch's mean is taken into the
// pixel's running mean, as include/umbra/device/film.h gives it. See
// include/umbra/device/device.h for sample passes and the counter devices
// share, include/umbra/device/camera_rays.h for the camera rays,
// include/umbra/device/sampler.h for the sampler and src/device/cpu/trace.h
// for how a ray is traced. A batch is a few passes spread over every pixel,
// so that each of the arena's threads renders whole rows of pixels; within
// a batch the render neither allocates nor locks
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#ifndef UMBRA_DEVICE_CPU_RENDER_H_
#define UMBRA_DEVICE_CPU_RENDER_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/camera_rays.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// The passes a CPU device takes in each batch: a few, so that a batch, its
// pixels spread over every thread of the arena, keeps the node busy for a
// while yet leaves the other devices the rest of the passes. Tuned by
// measuring.
inline constexpr std::uint32_t kPassesPerBatch = 4;

// What a CPU device renders with, besides its BVHs: the sampler's cache,
// empty until the first render, and the film, the planes of the render
// vars of the product rendering, one after another, each laid out as its
// render buffer.
struct Film {
  // The sampler's tables, kSamplerCacheSize bytes once initialized; the
  // same for every product.
  std::vector<std::byte> sampler_cache;
  // The planes, float32, as large as the largest product rendered so far:
  // it grows, never shrinks.
  std::vector<float> planes;
};

// Readies `film` to hold a film of `layout`, on the device's arena: its
// sampler's cache, the first time, and planes large enough. Logs, as the
// device `name` at debug level, the NUMA node of what it allocates.
void PrepareFilm(Film& film, const device::FilmLayout& layout,
                 std::string_view name);

// What the render of a product reads.
struct RenderInputs {
  // The device whose BVHs the camera rays are traced against.
  const CpuDevice* device;
  // The product's camera model.
  const device::CameraModel* camera;
  // The device's sampler cache, initialized.
  const void* sampler_cache;
};

// What a device renders a product into: the film's layout and the film.
struct FilmTarget {
  // Where each var's plane lies in `film`, and its channels.
  const device::FilmLayout* layout;
  // The planes, over the product's data window, at least layout->floats.
  std::span<float> film;
};

// Where a device takes its batches of passes from, and records them.
struct BatchSource {
  // The counter every device of the product takes passes from.
  device::PassCounter* counter;
  // The device's own log of the batches it renders.
  device::BatchLog* log;
};

// Renders the batches of passes it takes from `passes`' counter, recording
// each into its log, on the arena it runs in, into `target`, and writes the
// film into `host` after every batch or once after the last, as `frame`
// asks. Returns when the counter has no pass left; fails as
// PassCounter::ForEachBatch does.
[[nodiscard]] std::expected<void, core::Error> RenderBatches(
    const RenderInputs& inputs, const device::FrameParameters& frame,
    const BatchSource& passes, device::HostFilm& host,
    const FilmTarget& target);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_CPU_RENDER_H_
