// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The first stage of a path: the samples its camera ray takes, and the
// wavelengths it carries, drawn from
// the sampler of one sample of one pixel. It is the integrator's, not the
// sampler's nor the camera's, because it is where the three meet: the
// sampler (include/umbra/sampling/sampler.h) hands out well-stratified
// uniforms by domain, the pixel filter (include/umbra/film/pixel_filter.h)
// turns two of them into an offset within the pixel, and the camera
// (include/umbra/camera/camera_rays.h) maps the rest onto its lens and its
// shutter; one more gives the hero wavelength
// (include/umbra/spectrum/wavelengths.h). Single-source, on the hot path,
// without allocating (docs/adr/0003-no-allocations-on-the-hot-path.md); the
// wavefront path tracer's camera-ray stage
// (docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md) draws
// them so.

#pragma once

#include <array>
#include <cstdint>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/film_layout.h"
#include "umbra/film/pixel_filter.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// What the pixels of a batch are sampled with. It points into the device's
// own memory, and lives for the batch's render.
struct PixelSampling {
  // The product's camera model.
  const camera::CameraModel* camera;
  // The device's sampler cache, initialized (see
  // include/umbra/sampling/sampler.h).
  const void* sampler_cache;
  // The device's spectral tables, initialized (see
  // include/umbra/spectrum/spectral_tables.h).
  const spectrum::SpectralTables* spectral_tables;
  // The frame's number in the run (see device::FrameParameters). Without a
  // default, so that no backend leaves it out and draws every frame alike.
  std::uint32_t frame;
  // The passes of the batch: each pixel draws one sample per pass.
  device::PassBatch passes;
};

// The sampler of sample `index` of the pixel at `column` and `row`: the PMJ02
// sequence's index-th point, randomized for this pixel and the frame.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampling::Sampler SamplerOf(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    std::uint32_t index) UMBRA_NONBLOCKING {
  return {
      column,
      row,
      sampling::SamplerNumber(sampling.frame),
      sampling::SamplerNumber(index),
      sampling.sampler_cache,
  };
}

// The samples of a camera ray from `sampler`, that of one sample of a
// pixel: the first one or two dimensions of each of its domains, the best
// stratified, with the filter's uniforms already mapped to an offset by
// filter importance sampling. The lens and time stay uniform in [0, 1):
// GenerateRay maps them (see include/umbra/camera/camera_rays.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline camera::CameraSamples DrawCameraSamples(
    const sampling::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 2> filter{};
  std::array<float, 2> lens{};
  std::array<float, 1> time{};
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kPixelFilter))
      .drawSample<2>(filter.data());
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kLens))
      .drawSample<2>(lens.data());
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kTime))
      .drawSample<1>(time.data());
  return {
      .filter = film::SamplePixelFilter({filter.front(), filter.back()}),
      .lens = {lens.front(), lens.back()},
      .time = time.front(),
  };
}

// The wavelengths of the path of `sampler`, that of one sample of a pixel, in
// a domain of their own, so that they depend on none of its camera ray's
// samples.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::PathWavelengths
DrawWavelengths(const sampling::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 1> hero{};
  sampler.newDomain(static_cast<int>(sampling::SampleDomain::kWavelength))
      .drawSample<1>(hero.data());
  return spectrum::SampleWavelengths(hero.front());
}

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
