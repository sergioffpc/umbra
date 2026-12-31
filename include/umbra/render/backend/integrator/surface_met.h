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
// surface. A ray that leaves the point starts off the surface, so that it does
// not meet the same surface again (include/umbra/base/math/reach.h). How far
// off depends on how the device's test of the surface rounds, so the device
// finds the point and the starts:
//
// - A CPU device, and a GPU device for the lights' shapes, test the surface in
//   software. The point is o + t·d. How far off it may be grows with the size
//   of the numbers that placed it: the ray's origin, the step along the ray,
//   and the transform that places the surface in the world. Their sizes add up
//   to the reach of the point, and the starts follow from it
//   (SurfacePointAlong).
// - A GPU device tests a triangle in its ray tracing hardware. NVIDIA's OptiX
//   Toolkit gives the point and the starts there
//   (src/device/gpu/backend/wavefront.cu).
//
// The code is single-source (include/umbra/base/core/single_source.h), on the
// hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md). Each kind of device traces
// the ray its own way, and hands the hit to these functions
// (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).

#pragma once

#include <optional>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/reach.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/render/backend/guiding/guiding_field.h"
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
  // The point met, the normal of the surface's shape on the side that the ray
  // comes from, and where the rays that leave the point start.
  SurfacePoint surface;
  // The surface's base color, linear RGB in ACEScg.
  base::colorimetry::Color base_color;
};

// The point o + t·d where a ray from `origin` along `direction` meets a
// surface, at t = `parameter`, with the starts of the rays that leave it.
// `normal` is the surface's on the side the ray comes from. `placement` is
// how large the numbers are that place the surface in the world
// (base::math::ReachOf): the surface's own part of the reach. The point's
// reach adds up three parts: the placement, the ray's origin and the step
// along the ray. The starts lie off the surface by the distance that follows
// from it (base::math::OffSurface).
UMBRA_HOST_DEVICE [[nodiscard]] inline SurfacePoint SurfacePointAlong(
    const base::math::Pointf<base::math::World>& origin,
    const base::math::Directionf<base::math::World>& direction,
    base::math::RayParameter<float> parameter,
    const base::math::Normalf<base::math::World>& normal,
    const base::math::Reach& placement) UMBRA_NONBLOCKING {
  const base::math::Vectorf<base::math::World> step =
      parameter * direction.AsVector();
  const base::math::Reach reach =
      placement + base::math::Reach(origin) +
      base::math::Reach(base::math::Pointf<base::math::World>() + step);
  const base::math::Pointf<base::math::World> point = origin + step;
  return {
      .point = point,
      .normal = normal,
      .front = base::math::OffSurface(point, normal, reach),
      .back = base::math::OffSurface(point, -normal, reach),
  };
}

// The point where the ray of `met` meets the surface, ready to be shaded.
UMBRA_HOST_DEVICE [[nodiscard]] inline ShadedPoint ShadedPointAt(
    const SurfaceMet& met) UMBRA_NONBLOCKING {
  return {
      .surface = met.surface,
      .outgoing = -met.direction,
      .base_color = met.base_color,
      .time = met.time,
  };
}

// What the pixel of a camera ray averages of the surface of `met` that the ray
// meets: its distance in meters, its normal and its base color, and the main
// direction of `shown_field` at the point. `shown_field` is the frame's guiding
// field when the product has a guiding var, and null otherwise, so that a
// product without one reads no field. The direction is 0 where the field has no
// answer.
UMBRA_HOST_DEVICE [[nodiscard]] inline FirstSurface FirstSurfaceAt(
    const SurfaceMet& met,
    const guiding::GuidingField* UMBRA_NULLABLE shown_field) UMBRA_NONBLOCKING {
  base::math::Vectorf<base::math::World> guiding;
  if (shown_field != nullptr) {
    const std::optional<base::math::Directionf<base::math::World>> main =
        shown_field->MainDirection(met.surface.point, met.surface.normal);
    guiding = main.has_value() ? main->AsVector() : guiding;
  }
  return {
      .distance = base::math::DistanceAlong(met.direction, met.parameter),
      .normal = met.surface.normal.AsVector(),
      .base_color = met.base_color,
      .guiding = guiding,
  };
}

}  // namespace umbra::render::backend::integrator

UMBRA_ASSUME_NONNULL_END
