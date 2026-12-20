// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light that a path's ray meets on its way: the shape of an emitter, or
// the infinite emitters once the ray leaves the scene. Either adds to the
// path's light, and ends the path. The code is single-source, on the hot
// path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device
// traces the ray its own way, and hands the hit to these functions
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// A camera ray sees a light whole: no other way of drawing it exists. A ray
// that a BSDF drew could also have been drawn by next event estimation from
// the vertex it left. So its light is weighed against that estimate by
// multiple importance sampling (LightMet of
// include/umbra/render/backend/integrator/path_throughput.h). The weight
// needs the density with which next event estimation draws the same point
// or direction (include/umbra/render/backend/light/light_sampling.h).

#pragma once

#include <cstddef>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_sampling.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// A path as its ray reaches a light.
struct ArrivingPath {
  // What the path carries along the ray, β.
  spectrum::SampledSpectrum throughput{1.0F};
  // How the ray was drawn. The path's ratios follow from it (RatiosAfter).
  Scattering scattering;
  // The wavelengths the path carries.
  spectrum::PathWavelengths wavelengths;
  // The bounces the path made before the ray: 0 for a camera ray.
  BounceCount bounces;
};

namespace light_met_internal {

// The weight of `path`: its throughput, and the ratios its scattering
// leaves.
UMBRA_HOST_DEVICE [[nodiscard]] inline PathWeight WeightOf(
    const ArrivingPath& path) UMBRA_NONBLOCKING {
  return {
      .throughput = path.throughput,
      .ratios = RatiosAfter(path.scattering),
  };
}

}  // namespace light_met_internal

// The light that the infinite emitters of `table` send back along a ray that
// leaves the scene as `escape` says, weighed for `path`. It is black when
// no infinite emitter sees the ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum EscapedLight(
    const light::EmitterTable& table, const ArrivingPath& path,
    const light::Escape& escape,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  spectrum::SampledSpectrum light;
  // By index: a range over a span of device memory is no cheaper.
  for (std::size_t index = 0; index < table.infinite.size(); ++index) {
    const light::EmitterIndex emitter =
        table.infinite.subspan(index, 1).front();
    const spectrum::SampledSpectrum radiance = light::InfiniteEmissionOf(
        table, emitter, escape, path.wavelengths, tables);
    if (IsBlack(radiance)) {
      continue;
    }
    const density::SpectralDensity<DirectionDensity> density =
        path.bounces == BounceCount()
            ? density::SpectralDensity(DirectionDensity())
            : light::DensityToward(table, emitter, escape.time,
                                   escape.direction);
    light = light + LightMet(light_met_internal::WeightOf(path),
                             path.scattering, radiance, density);
  }
  return light;
}

// Where a path's ray meets the shape of an emitter.
struct EmitterMet {
  // The emitter, by its index in the table.
  light::EmitterIndex emitter;
  // The side of the shape the ray meets.
  light::EmitterSide side = light::EmitterSide::kFront;
  // The normal of that side, facing the ray.
  base::math::Normalf<base::math::World> normal;
  // The ray's origin.
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of unit length.
  base::math::Directionf<base::math::World> direction;
  // The ray's time, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
  // The t of the hit along the ray.
  base::math::RayParameter<float> parameter{0.0F};
};

// The light that the emitter of `met`, of `table`, sends back along the ray
// that meets it, weighed for `path`. It is black from the side that does not
// emit.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum EmitterLight(
    const light::EmitterTable& table, const ArrivingPath& path,
    const EmitterMet& met,
    const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (met.side == light::EmitterSide::kBack) {
    return {};
  }
  const spectrum::SampledSpectrum radiance = light::EmissionOf(
      table,
      {
          .emitter = met.emitter,
          .time = met.time,
          .departure = {.normal = met.normal, .toward = -met.direction},
      },
      path.wavelengths, tables);
  if (IsBlack(radiance)) {
    return {};
  }
  const density::SpectralDensity<DirectionDensity> density =
      path.bounces == BounceCount()
          ? density::SpectralDensity(DirectionDensity())
          : light::DensityOf(
                table, {.point = met.origin, .time = met.time}, met.emitter,
                met.origin + (met.parameter * met.direction.AsVector()));
  return LightMet(light_met_internal::WeightOf(path), path.scattering, radiance,
                  density);
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
