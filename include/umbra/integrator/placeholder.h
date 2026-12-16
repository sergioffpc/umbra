// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator, which GPU devices render with. It computes no
// light. It shows the base color of what each camera ray meets first:
//
// - the base color of the material of a triangle
//   (include/umbra/material/base_color.h);
// - the color of a light whose shape the ray meets;
// - black where the ray meets nothing.
//
// It also gives that base color as the albedo, the distance to the first hit,
// and the geometric normal there. A CPU device renders direct light instead
// (include/umbra/integrator/direct_light.h). The code is single-source, and
// runs on the hot path without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The color travels as light does: each sample draws the four wavelengths of
// a path, uplifts the base color to its spectrum at them, and reduces that to
// the CIE XYZ the film holds
// (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md). A surface
// shows its reflectance under an even light of ACEScg's white, of radiance 1
// from every direction, and a light's shape the light it is authored with
// (include/umbra/spectrum/uplift.h). So one sample of a color is noisy, and a
// pixel converges to the base colors it covers, a reflectance clamped to
// [0, 1]. The albedo, which no light carries, stays ACEScg, free of noise.
//
// It is a template over the trace of a camera ray, which a GPU device does by
// OptiX, and a host test by a function of its own. The device takes the value
// into its film (include/umbra/film/accumulation.h).

#pragma once

#include <cstdint>

#include "umbra/camera/camera_rays.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"
#include "umbra/film/accumulation.h"
#include "umbra/integrator/camera_samples.h"
#include "umbra/integrator/pixel_sums.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/sampler.h"
#include "umbra/spectrum/observer.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/uplift.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator {

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // Along the ray; kNoHitDistance when it meets nothing.
  core::Meters<float> distance = kNoHitDistance;
  // The geometric normal, facing the ray: its dot product with the ray's
  // direction is not positive. It is +Z when the ray meets nothing, since every
  // normal has unit length.
  math::Normalf<math::World> normal =
      math::Normalf<math::World>::Along({0.0F, 0.0F, 1.0F});
  // The base color of what it meets, linear RGB in ACEScg: its material's,
  // or a light's own color; 0 when it meets nothing.
  device::Color base_color;
  // What that color measures: a material's reflectance, or a light's
  // illuminant.
  spectrum::SpectralKind kind = spectrum::SpectralKind::kReflectance;
};

namespace placeholder_internal {

// What the observer sees of `hit` at the wavelengths `sampler` draws the path:
// the light of a light's shape, or the white a surface reflects.
UMBRA_HOST_DEVICE [[nodiscard]] inline device::Xyz SeenOf(
    const FirstHit& hit, const sampling::Sampler& sampler,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  const spectrum::PathWavelengths wavelengths = DrawWavelengths(sampler);
  const spectrum::SampledSpectrum color =
      spectrum::Uplift(hit.base_color, hit.kind, wavelengths, tables);
  const spectrum::SampledSpectrum radiance =
      hit.kind == spectrum::SpectralKind::kIlluminant
          ? color
          : color * spectrum::WhiteAt(wavelengths, tables);
  return spectrum::ToXyz(radiance, wavelengths, tables);
}

}  // namespace placeholder_internal

// The placeholder integrator's value of the pixel at `column` and `row` over
// the passes of `sampling`, whose camera rays `trace`, callable as
// FirstHit(const CameraRay&), finds the first hits of: the mean of the
// batch's samples, summed in registers. Pass s of frame f draws from the
// sampler of (column, row, frame f, index s), so a pixel gets the same
// samples on every device, whichever renders the pass, and others at
// another frame. An empty batch gives zeros, which UpdateMean then ignores.
template <typename Trace>
UMBRA_HOST_DEVICE [[nodiscard]] inline film::PixelValue PlaceholderPixel(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    const Trace& trace) UMBRA_NONBLOCKING {
  PixelSums sums;
  for (std::uint32_t index = sampling.passes.first; index < sampling.passes.end;
       ++index) {
    const sampling::Sampler sampler = SamplerOf(sampling, column, row, index);
    const camera::CameraRay ray = camera::GenerateRay(
        *sampling.camera, column, row, DrawCameraSamples(sampler));
    const FirstHit hit = trace(ray);
    if (hit.distance != kNoHitDistance) {
      sums.AddHit(hit.distance, hit.normal, hit.base_color);
      sums.AddLight(placeholder_internal::SeenOf(hit, sampler,
                                                 *sampling.spectral_tables));
    } else {
      sums.AddMiss();
    }
  }
  return sums.MeanOver(sampling.passes.size());
}

}  // namespace umbra::integrator

UMBRA_ASSUME_NONNULL_END
