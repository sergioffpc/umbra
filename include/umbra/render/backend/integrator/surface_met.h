// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a path takes of a surface that its ray meets: the point it shades
// there, and, for a camera ray, the first surface its pixel sums. The code is
// single-source, on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device
// traces the ray its own way, and hands the hit to these functions
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
// The point is computed in floats from the ray: o + t·d. Its rounding error
// grows with the numbers that placed it: the ray's origin, the step along the
// ray, and the instance's transform. Their sizes add up to the point's reach,
// which moves the rays that leave the point off its surface
// (include/umbra/base/math/reach.h).

#pragma once

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/backend/integrator/direct_light.h"
#include "umbra/render/backend/integrator/pixel_sums.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator {

// Where a path's ray meets a surface, as a device's trace finds it.
struct SurfaceMet {
  // The ray's origin.
  base::math::Pointf<base::math::World> origin;
  // The ray's direction, of unit length.
  base::math::Directionf<base::math::World> direction;
  // The ray's time, within the shutter.
  base::quantity::ShutterFraction time{0.0F};
  // The t of the hit along the ray.
  base::math::RayParameter<float> parameter{0.0F};
  // The surface's geometric normal, facing the ray.
  base::math::Normalf<base::math::World> normal;
  // How large the numbers are that place the instance's surface in the
  // world (base::math::ReachOf).
  base::math::Reach placement;
  // The surface's base color, linear RGB in ACEScg.
  base::colorimetry::Color base_color;
};

// The point of the surface of `met`, ready for its light to be sampled. Its
// reach adds the instance's, the ray's origin's and the step's along the ray.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShadedPoint ShadedPointAt(
    const SurfaceMet& met) UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::World> step =
      met.parameter * met.direction.AsVector();
  const base::math::Reach reach =
      met.placement + base::math::Reach(met.origin) +
      base::math::Reach(base::math::Pointf<base::math::World>() + step);
  return {
      .surface =
          {
              .point = met.origin + step,
              .normal = met.normal,
              .reach = reach,
          },
      .outgoing = -met.direction,
      .base_color = met.base_color,
      .time = met.time,
  };
}

// The surface of `met`, met by a camera ray, as the ray's pixel sums it: its
// distance, normal and base color.
UMBRA_HOST_DEVICE [[nodiscard]] inline FirstSurface FirstSurfaceAt(
    const SurfaceMet& met) UMBRA_NONBLOCKING {
  return {
      .distance = base::math::DistanceAlong(met.direction, met.parameter),
      .normal = met.normal.AsVector(),
      .base_color = met.base_color,
  };
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
