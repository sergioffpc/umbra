// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light that a path's own ray meets on its way. A path that leaves a
// surface goes on along a ray, and that ray may end at light in two ways:
//
// - it meets the shape of a light, such as a glowing sphere;
// - it meets nothing, and leaves the scene. It then sees the lights that
//   surround the scene from far away, such as a dome that holds the sky. These
//   are the infinite emitters
//   (include/umbra/render/backend/light/infinite_lights.h).
//
// Either way, the light adds to the path, and the path ends.
//
// How much the light counts depends on where the ray comes from. A ray from the
// camera sees the light whole, since no other way of finding that light exists.
// A ray that leaves a surface finds a light that the path also looks for in
// another way: at that same surface, next event estimation draws a point on a
// light. So the two share the light by multiple importance sampling (LightMet
// of include/umbra/render/backend/integrator/path_throughput.h). The share
// needs one number that this file finds: how likely next event estimation was
// to draw the same direction
// (include/umbra/render/backend/light/light_sampling.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device traces
// the ray its own way, and hands what the ray met to these functions
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).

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
  // β, the path throughput along the ray: how much of the light that the ray
  // meets reaches the camera.
  spectrum::SampledSpectrum throughput{1.0F};
  // How the ray was drawn. The path's hero ratios follow from it
  // (RatiosAfter).
  Scattering scattering;
  // The wavelengths the path carries.
  spectrum::PathWavelengths wavelengths;
  // The bounces the path made before the ray: 0 for a camera ray.
  BounceCount bounces;
};

namespace light_met_internal {

// What `path` carries along its ray: its throughput, and the hero ratios that
// its scattering gives.
UMBRA_HOST_DEVICE [[nodiscard]] inline PathWeight WeightOf(
    const ArrivingPath& path) UMBRA_NONBLOCKING {
  return {
      .throughput = path.throughput,
      .ratios = RatiosAfter(path.scattering),
  };
}

}  // namespace light_met_internal

// What the infinite emitters of `table` add to `path`, when its ray leaves the
// scene as `escape` says. Each emitter that shines from the ray's direction
// adds its light, shared with next event estimation. The result is black when
// none does.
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
    // Next event estimation cannot draw a camera ray, so its density is 0.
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
  // How far along the ray the hit lies: t of the ray
  // (include/umbra/base/math/ray.h).
  base::math::RayParameter<float> parameter{0.0F};
};

// What the emitter of `met`, one of `table`, adds to `path`, when the path's
// ray meets its shape. The light is shared with next event estimation. The
// result is black when the ray meets the back of the shape, which gives off no
// light.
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
  // Next event estimation cannot draw a camera ray, so its density is 0.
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
