// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a path takes from a surface that its ray meets. A device traces the ray,
// and finds which surface it meets and how far along. Two things come out of
// that hit:
//
// - The point to shade: where it lies, which way the surface faces, and its
//   color. Every ray that meets a surface gives one. The light at the point
//   follows from it (include/umbra/render/backend/integrator/direct_light.h).
// - The first surface: its distance, its normal and its base color. Only the
//   camera's ray gives one, and its pixel averages them beside the light
//   (include/umbra/render/backend/integrator/pixel_sums.h).
//
// Finding the point. A ray starts at o and goes in the direction d. After a
// distance t, it is at o + t·d. For example, a ray from (0, 0, 5) that goes
// along (0, 0, −1) for 3 m is at (0, 0, 2).
//
// Floats round each step of that sum, so the point lies a tiny bit off the
// surface. How far off it may be grows with the size of the numbers that placed
// it: the ray's origin, the step along the ray, and the transform that places
// the surface in the world. Their sizes add up to the reach of the point. A ray
// that leaves the point starts off the surface by a distance that follows from
// the reach, so that it does not meet the same surface again
// (include/umbra/base/math/reach.h).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device traces
// the ray its own way, and hands the hit to these functions
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).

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
  // How far along the ray the hit lies: t of the ray
  // (include/umbra/base/math/ray.h).
  base::math::RayParameter<float> parameter{0.0F};
  // The normal of the surface's shape, on the side that the ray comes from.
  base::math::Normalf<base::math::World> normal;
  // How large the numbers are that place the surface in the world
  // (base::math::ReachOf). It is the surface's own part of the reach.
  base::math::Reach placement;
  // The surface's base color, linear RGB in ACEScg.
  base::colorimetry::Color base_color;
};

// The point where the ray of `met` meets the surface, ready to be shaded. Its
// reach adds up three parts: the surface's placement, the ray's origin and
// the step along the ray.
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

// What the pixel of a camera ray averages of the surface of `met` that the ray
// meets: its distance in meters, its normal and its base color.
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
