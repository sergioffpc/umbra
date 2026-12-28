// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a path starts. The camera's ray is the first ray of a path, and several
// things about it are left to chance. This file draws them, for one sample of
// one pixel:
//
//   what is drawn          why it varies from sample to sample
//   a place in the pixel   a pixel is a small square, not a point, and the
//                          image may change inside it
//   a point on the lens    a lens gathers light over its whole opening, so what
//                          is out of focus blurs
//   a time                 the shutter stays open for a while, so what moves
//                          blurs
//   the wavelengths        light is a mixture of all colors, and a path carries
//                          four of them
//
// The mean of many samples, each with other draws, is the color of the pixel
// (include/umbra/render/backend/sampler/sampler.h).
//
// The random numbers come from the sampler. Each of the four draws has a domain
// of its own: a separate set of random numbers, well spread for that draw. So
// the time of a sample says nothing about its place in the pixel, for example.
//
// The file belongs to the integrator because it joins four other parts of the
// renderer:
//
// - The sampler gives random numbers spread evenly over [0, 1)
//   (include/umbra/render/backend/sampler/sampler.h).
// - The pixel filter turns two of them into an offset within the pixel
//   (include/umbra/render/backend/pixel/pixel_filter.h).
// - The camera turns three more into a point on its lens and a time of its
//   shutter (include/umbra/render/backend/camera/camera_rays.h).
// - One more gives the hero wavelength, which the other three follow
//   (include/umbra/render/backend/spectrum/wavelengths.h).
//
// The wavefront stage that generates the camera rays calls these functions
// (docs/adr/0011-a-wavefront-path-tracer-with-single-source-stages.md). They
// are single-source (include/umbra/base/core/single_source.h), on the hot path,
// and do not allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <array>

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

// What a device needs to start the paths of a batch. A batch is the sample
// passes that the device renders at once, a step of its image tiles
// (include/umbra/contract/pass/pass_feed.h). PixelSampling points into the
// device's own memory, and lives while the device renders the batch. Its maker
// names every field.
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

// The sampler of the sample that pass `pass` takes of `pixel`. The samples of
// a pixel follow a sequence of well-spread points, the PMJ02 sequence
// (include/umbra/render/backend/sampler/sampler.h). Pass s takes the s-th
// point of it. The sequence is shuffled for this pixel and this frame, so no
// two pixels repeat one pattern. The sampler takes the pixel, the frame and
// the pass as raw numbers.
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

// Draws the place in the pixel, the point on the lens and the time of one
// camera ray. `sampler` is the sampler of one sample of a pixel. The function
// takes the first one or two numbers of each domain, which are the best spread.
//
// The place in the pixel comes back as an offset, drawn as the pixel filter
// says. The lens and the time come back as numbers spread evenly over [0, 1).
// GenerateRay turns them into a point of the lens and a time
// (include/umbra/render/backend/camera/camera_rays.h).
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

// Draws the four wavelengths of a path. `sampler` is the sampler of one sample
// of a pixel. The wavelengths have a domain of their own, so they do not
// follow from the camera ray's place, lens point or time.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::PathWavelengths
DrawWavelengths(const sampler::Sampler& sampler) UMBRA_NONBLOCKING {
  std::array<float, 1> hero{};
  sampler.newDomain(static_cast<int>(sampler::SampleDomain::kWavelength))
      .drawSample<1>(hero.data());
  return spectrum::SampleWavelengths(hero.front());
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
