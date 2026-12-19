// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The placeholder integrator, which GPU devices render with. It computes no
// light. It shows the base color of what each camera ray meets first:
//
// - the base color of the material of a triangle
//   (include/umbra/render/backend/material/base_color.h);
// - the color of a light whose shape the ray meets;
// - black where the ray meets nothing.
//
// It also gives that base color as the albedo, the distance to the first
// hit, and the geometric normal there. A CPU device renders direct light
// instead (include/umbra/render/backend/integrator/direct_light.h). The code is
// single-source, on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The color travels as light does
// (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md):
//
// 1. Each sample draws the four wavelengths of a path.
// 2. The sample uplifts the base color to its spectrum at those wavelengths
//    (include/umbra/render/backend/spectrum/uplift.h).
// 3. The sample reduces that spectrum to the CIE XYZ that the film holds.
//
// A surface shows its reflectance under an even light of ACEScg's white. That
// light has radiance 1 from every direction. A light's shape shows the light
// it is authored with. So one sample of a color is noisy. A pixel converges
// to the base colors it covers, each a reflectance clamped to [0, 1]. The
// albedo carries no light, so it stays in ACEScg, free of noise.
//
// The integrator is a template over the trace of a camera ray. A GPU device
// traces by OptiX, and a host test by a function of its own. The device takes
// the pixel's value into its film
// (include/umbra/render/backend/pixel/accumulation.h).

#pragma once

#include <cstdint>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/camera/camera_rays.h"
#include "umbra/render/backend/integrator/camera_samples.h"
#include "umbra/render/backend/integrator/pixel_sums.h"
#include "umbra/render/backend/pixel/accumulation.h"
#include "umbra/render/backend/sampler/sampler.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// The first hit of a camera ray, as a device's trace finds it.
struct FirstHit {
  // The distance along the ray. It is kNoHitDistance when the ray meets
  // nothing.
  base::quantity::Meters<float> distance = kNoHitDistance;
  // The geometric normal, facing the ray: its dot product with the ray's
  // direction is not positive. It is +Z when the ray meets nothing, since
  // every normal has unit length.
  base::math::Normalf<base::math::World> normal =
      base::math::Normalf<base::math::World>::Along({0.0F, 0.0F, 1.0F});
  // The base color of what the ray meets, linear RGB in ACEScg. It is a
  // material's base color, or a light's own color. It is 0 when the ray meets
  // nothing.
  base::colorimetry::Color base_color;
  // What that color measures: a material's reflectance, or a light's
  // illuminant.
  spectrum::SpectralKind kind = spectrum::SpectralKind::kReflectance;
};

namespace placeholder_internal {

// What the observer sees of `hit`, at the wavelengths that `sampler` draws
// for the path. It sees the light of a light's shape, or the white light that
// a surface reflects.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::colorimetry::Xyz SeenOf(
    const FirstHit& hit, const sampler::Sampler& sampler,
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

// The placeholder integrator's sums of the pixel at `column` and `row`, over
// the passes of `sampling`. The sums take each of the batch's samples, in
// registers, and drop those that are not finite. Their mean is the pixel's
// value. `trace` finds the first hit of each camera ray. It is callable as
// FirstHit(const CameraRay&).
//
// Pass s of frame f draws from the sampler of (column, row, frame f, pass
// s). So a pixel gets the same samples on every device, whichever device
// renders the pass. Another frame gives other samples. An empty batch keeps
// no sample.
template <typename Trace>
UMBRA_HOST_DEVICE [[nodiscard]] inline PixelSums PlaceholderPixel(
    const PixelSampling& sampling, std::int32_t column, std::int32_t row,
    const Trace& trace) UMBRA_NONBLOCKING {
  PixelSums sums;
  for (base::quantity::PassIndex pass = sampling.passes.first;
       pass < sampling.passes.end; ++pass) {
    const sampler::Sampler sampler = SamplerOf(sampling, column, row, pass);
    const camera::CameraRay ray = camera::GenerateRay(
        *sampling.camera, column, row, DrawCameraSamples(sampler));
    const FirstHit hit = trace(ray);
    if (hit.distance != kNoHitDistance) {
      sums.Add({
          .seen = placeholder_internal::SeenOf(hit, sampler,
                                               *sampling.spectral_tables),
          .first =
              {
                  .distance = hit.distance,
                  .normal = hit.normal.AsVector(),
                  .base_color = hit.base_color.rgb,
              },
      });
    } else {
      sums.Add({.seen = {}, .first = {}});
    }
  }
  return sums;
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
