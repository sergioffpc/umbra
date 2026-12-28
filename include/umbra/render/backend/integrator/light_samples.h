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
//    from. A ray that meets nothing gives infinity (LightDistance).
// 4. When the path has ended, its light is L. All that it gained after
//    record k, L − Lₖ, came back along the direction of bounce k, weighed by
//    βₖ₊₁. So the light that came back along it is, at each wavelength,
//
//      (L − Lₖ) / βₖ₊₁
//
//    The sample holds the mean of the four wavelengths whose β is above 0
//    (LightSampleOf).
//
// The light of a path changes between bounce k and the ray of bounce k + 1
// only by the light that the shadow ray of bounce k adds. So a device does
// steps 2 and 3 together, as it traces the ray after a bounce: the light
// before that ray is Lₖ, and the ray's hit gives the distance (EndRecord).
//
// Each device keeps the records where its paths lie (src/device/cpu/learning.h,
// src/device/gpu/backend/learning.h). Which records a path keeps, and the
// math of every step, are here, so that every device keeps the same samples
// of the same paths. A path keeps at most kMostSampledBounces samples, one
// per record: so an output with room for kMostSampledBounces samples of each
// path of a batch never overflows, and each device asserts it where it writes
// (LightSampleRoom). The file is single-source
// (include/umbra/base/core/single_source.h), and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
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

// Whether the bounce of a path after `bounces` bounces keeps a record (step
// 1): a path keeps one of each of its first kMostSampledBounces bounces.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr bool IsRecordedBounce(
    BounceCount bounces) UMBRA_NONBLOCKING {
  return bounces.Value() < contract::pass::kMostSampledBounces;
}

// How far the light came from, along a ray of `direction` that met something
// at `parameter`, or from infinitely far when it met nothing (step 3).
UMBRA_HOST_DEVICE [[nodiscard]] inline base::quantity::Meters<float>
LightDistance(const base::math::Directionf<base::math::World>& direction,
              const std::optional<base::math::RayParameter<float>>& parameter)
    UMBRA_NONBLOCKING {
  return parameter.has_value()
             ? base::math::DistanceAlong(direction, *parameter)
             : base::quantity::Meters<float>(
                   std::numeric_limits<float>::infinity());
}

// Ends the last record of a path, which holds `recorded` records in
// `records`, as the ray after its `bounces` bounces is traced: the record of
// the bounce before the ray keeps `light`, the path's light before the ray
// (step 2), and `distance`, how far the ray went (step 3, LightDistance).
// Does nothing for a camera ray, after no bounce, or for the ray of a bounce
// that kept no record.
UMBRA_HOST_DEVICE inline void EndRecord(
    std::span<BounceRecord> records, BounceCount recorded, BounceCount bounces,
    const spectrum::SampledSpectrum& light,
    base::quantity::Meters<float> distance) UMBRA_NONBLOCKING {
  if (bounces == BounceCount() || recorded != bounces) {
    return;
  }
  BounceRecord& record = records.subspan(bounces.Value() - 1, 1).front();
  record.light = light;
  record.distance = distance;
}

// The most light samples that a batch of `paths` paths, one per sample,
// keeps: one per record of each path. Every device makes this room for a
// learning render.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr contract::pass::LightSampleCount
LightSampleRoom(base::quantity::SampleTotal paths) UMBRA_NONBLOCKING {
  return contract::pass::LightSampleCount(paths.Value() *
                                          contract::pass::kMostSampledBounces);
}

// Writes into `into` the light samples of `records`, the records of a path
// whose light ended as `light` (step 4), and returns how many: one for each
// record whose numbers keep the rules of a light sample (LightSampleOf).
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint32_t KeepLightSamples(
    std::span<const BounceRecord> records,
    const spectrum::SampledSpectrum& light,
    std::span<contract::pass::LightSample, contract::pass::kMostSampledBounces>
        into) UMBRA_NONBLOCKING {
  UMBRA_DEBUG_ASSERT(records.size() <= into.size(),
                     "a path keeps at most kMostSampledBounces records");
  std::uint32_t kept = 0;
  for (const BounceRecord& record : records) {
    const std::optional<contract::pass::LightSample> sample =
        LightSampleOf(record, light);
    if (sample.has_value()) {
      into.subspan(kept, 1).front() = *sample;
      ++kept;
    }
  }
  return kept;
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
