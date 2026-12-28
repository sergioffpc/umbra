// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the bounces of a path give the light samples of a learning phase
// (include/umbra/contract/pass/learning.h), on every device. This file owns
// the bounce record.
//
// The problem. A light sample says how much light came back along the
// direction that a bounce drew. A path adds its light forward: each light it
// finds is added to the one sum it carries, weighed by its throughput β, the
// share of that light that reaches the camera. When the path is at a bounce,
// the light that will come back along the new direction is not found yet.
//
// The solution. Each path keeps a record of each of its first
// contract::pass::kMostSampledBounces bounces, and the light comes from the
// records once the path has ended:
//
//   camera ─▶ bounce 0 ─▶ bounce 1 ─▶ bounce 2 ─▶ ... ─▶ the path ends
//             record 0    record 1    record 2
//
// 1. At bounce k, the record keeps where the bounce was, the direction that it
//    drew, the density of that direction, and β after the bounce, βₖ₊₁
//    (RecordOf).
// 2. Once the shadow rays of bounce k are traced, the record keeps the path's
//    light so far, Lₖ. That light reached the camera by bounce k and before,
//    and none of it came along the new direction.
// 3. The next ray's hit gives the record its distance: how far the light came
//    from. A ray that meets nothing gives infinity.
// 4. When the path has ended, its light is L. All that it gained after
//    record k, L − Lₖ, came back along the direction of bounce k, weighed by
//    βₖ₊₁. So the light that came back along it is, at each wavelength,
//
//      (L − Lₖ) / βₖ₊₁
//
//    The sample holds the mean of the four wavelengths whose β is above 0
//    (LightSampleOf).
//
// Each device keeps the records where its paths lie, and does steps 2 and 3
// as its stages trace the rays (src/device/cpu/learning.h,
// src/device/gpu/backend/learning.h). The math of steps 1 and 4 is here, so
// that every device keeps the same samples of the same paths. The file is
// single-source (include/umbra/base/core/single_source.h), and never
// allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <cstddef>
#include <optional>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// What a path keeps of one of its bounces (see the file's description).
struct BounceRecord {
  // Where the bounce was: where its ray starts.
  base::math::Pointf<base::math::World> position;
  // The direction it drew, of unit length.
  base::math::Vectorf<base::math::World> direction;
  // The density per steradian with which it drew the direction: the mean of
  // the four wavelengths', or 0 for a delta.
  DirectionDensity density;
  // How far the light came from, once the next ray is traced: the hit's
  // distance, or infinity.
  base::quantity::Meters<float> distance;
  // β after the bounce.
  spectrum::SampledSpectrum throughput;
  // The path's light once the shadow rays of the bounce are traced.
  spectrum::SampledSpectrum light;
};

// The record of a bounce that drew the ray from `origin` along `direction`,
// as `scattering` says, and left the path with β `throughput` (step 1). Its
// distance and its light are 0, until the device keeps them.
UMBRA_HOST_DEVICE [[nodiscard]] inline BounceRecord RecordOf(
    const base::math::Pointf<base::math::World>& origin,
    const base::math::Vectorf<base::math::World>& direction,
    const Scattering& scattering,
    const spectrum::SampledSpectrum& throughput) UMBRA_NONBLOCKING {
  return {
      .position = origin,
      .direction = direction,
      .density = scattering.density.Visit(
          [](const density::SpectralDensity<DirectionDensity>& drawn)
              UMBRA_NONBLOCKING { return drawn.Mean(); },
          [](density::Delta /*delta*/)
              UMBRA_NONBLOCKING { return DirectionDensity(); }),
      .distance = {},
      .throughput = throughput,
      .light = {},
  };
}

namespace light_samples_internal {

// Calls `visit` with β after `record`, and the light that a path whose light
// ended as `light` gained after it, at each wavelength of the lanes `kLanes`.
template <std::size_t... kLanes, typename Visit>
UMBRA_HOST_DEVICE inline void ForEachLane(
    const BounceRecord& record, const spectrum::SampledSpectrum& light,
    std::index_sequence<kLanes...> /*lanes*/,
    const Visit& visit) UMBRA_NONBLOCKING {
  (visit(std::get<kLanes>(record.throughput.Lanes()),
         std::get<kLanes>(light.Lanes()) -
             std::get<kLanes>(record.light.Lanes())),
   ...);
}

}  // namespace light_samples_internal

// The light sample of `record` in a path whose light ended as `light` (step
// 4), or none when its numbers break the rules of a light sample
// (contract::pass::IsLightSample): when no wavelength's β is above 0, when it
// was drawn by a delta, or when its ray met something at no distance.
UMBRA_HOST_DEVICE
[[nodiscard]] inline std::optional<contract::pass::LightSample> LightSampleOf(
    const BounceRecord& record,
    const spectrum::SampledSpectrum& light) UMBRA_NONBLOCKING {
  // The sum, over the wavelengths whose β is above 0, of the light gained
  // after the record over β, and the count of those wavelengths.
  float sum = 0.0F;
  float counted = 0.0F;
  light_samples_internal::ForEachLane(
      record, light, std::make_index_sequence<density::kPathWavelengths>(),
      [&sum, &counted](float throughput, float gained) UMBRA_NONBLOCKING {
        if (throughput > 0.0F) {
          sum += gained / throughput;
          counted += 1.0F;
        }
      });
  if (counted == 0.0F) {
    return std::nullopt;
  }
  // A NaN stays NaN, and breaks the rules of a light sample.
  const float mean = sum / counted;
  const contract::pass::LightSample sample{
      .position = record.position,
      .direction = record.direction,
      .light = mean < 0.0F ? 0.0F : mean,
      .density = record.density.Value(),
      .distance = record.distance,
  };
  if (!contract::pass::IsLightSample(sample)) {
    return std::nullopt;
  }
  return sample;
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
