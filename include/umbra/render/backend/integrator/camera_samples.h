// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The first step of a path: the samples its camera ray takes, and the
// wavelengths it carries. The sampler of one sample of one pixel draws them
// all. The wavefront stage that generates camera rays draws them so
// (docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md). The
// code is single-source, on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// This file belongs to the integrator, not to the sampler or the camera,
// because the three meet here:
//
// - The sampler hands out well-stratified uniform numbers by domain
//   (include/umbra/render/backend/sampler/sampler.h).
// - The pixel filter turns two of them into an offset within the pixel
//   (include/umbra/render/backend/pixel/pixel_filter.h).
// - The camera maps three more onto its lens and its shutter
//   (include/umbra/render/backend/camera/camera_rays.h).
// - One more gives the hero wavelength
//   (include/umbra/render/backend/spectrum/wavelengths.h).

#pragma once

#include <array>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/pixel/pixel_filter.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// What the pixels of a batch are sampled with. It points into the device's
// own memory, and lives while the device renders the batch. Its maker names
// every field.
// NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): made whole
struct PixelSampling {
  // The product's camera model.
  const camera::CameraModel* camera;
  // The device's sampler cache, initialized (see
  // include/umbra/render/backend/sampler/sampler.h).
  const void* sampler_cache;
  // The device's spectral tables, initialized (see
  // include/umbra/render/backend/spectrum/spectral_tables.h).
  const spectrum::SpectralTables* spectral_tables;
  // The frame's number in the run (see contract::product::FrameParameters). It
  // has no default, so no device backend can leave it out and draw every frame
  // alike.
  base::quantity::FrameIndex frame;
  // The passes of the batch: each pixel draws one sample per pass.
  contract::film::PassBatch passes;
};

// The sampler of the sample that pass `pass` draws of `pixel`. Pass s draws
// the s-th point of the PMJ02 sequence, randomized for this pixel and the
// frame. The sampler takes the pixel, the frame and the pass as raw numbers.
UMBRA_HOST_DEVICE [[nodiscard]] inline sampler::Sampler SamplerOf(
    const PixelSampling& sampling,
    const base::math::Point2i<base::math::Raster>& pixel,
    base::quantity::PassIndex pass) UMBRA_NONBLOCKING {
  return {
      pixel.x(),
      pixel.y(),
      sampler::SamplerNumber(sampling.frame),
      sampler::SamplerNumber(pass),
      sampling.sampler_cache,
  };
}

// The samples of a camera ray, drawn by `sampler`, the sampler of one sample
// of a pixel. The function takes the first one or two dimensions of each
// domain, which are the best stratified. Filter importance sampling maps the
// filter's uniforms to an offset in the pixel. The lens and time samples stay
// uniform in [0, 1). GenerateRay maps them
// (see include/umbra/render/backend/camera/camera_rays.h).
UMBRA_HOST_DEVICE [[nodiscard]] inline camera::CameraSamples DrawCameraSamples(
    const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 2> filter{};
  std::array<float, 2> lens{};
  std::array<float, 1> time{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kPixelFilter))
      .drawSample<2>(filter.data());
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kLens))
      .drawSample<2>(lens.data());
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kTime))
      .drawSample<1>(time.data());
  return {
      .filter = pixel::SamplePixelFilter({filter.front(), filter.back()}),
      .lens = {lens.front(), lens.back()},
      .time = base::quantity::ShutterFraction(time.front()),
  };
}

// The wavelengths of the path that `sampler` draws, for one sample of a
// pixel. The wavelengths have a domain of their own. So they depend on none
// of the camera ray's samples.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::PathWavelengths
DrawWavelengths(const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 1> hero{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kWavelength))
      .drawSample<1>(hero.data());
  return spectrum::SampleWavelengths(hero.front());
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
