// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Distant lights and domes: how a direction toward one is drawn at random, how
// likely that direction is, and what a ray sees when it leaves the scene. This
// file owns what an infinite emitter is.
//
// Infinite emitters. The sun is so far away that every point of a scene sees it
// in the same direction, and at the same size. Walking across a field does not
// change where the sun stands. The same holds for the sky. An infinite emitter
// is a light treated as if it were infinitely far. Its light depends only on
// the direction, and not on where the lit point is. There are two kinds:
//
// - a distant light, such as the sun, shines from one part of the sky;
// - a dome shines from all around, as the sky does.
//
// No point on such a light can be drawn, since it has no place. So the sample
// is a direction. What each sends is in
// include/umbra/render/backend/light/emitter.h.
//
// A distant light. It lies toward the +Z of its own frame. Seen from the scene,
// it is a disk, and the directions to it fill a cone about +Z. The cone's
// half-angle θ goes from the axis to the rim. The sun's is about 0.265°, half
// of the 0.53° that the sun measures across.
//
// Drawing within the cone. Every direction of the cone has to be equally
// likely. Take all directions from a point as the points of a sphere of radius
// 1 around it. The cone cuts a cap off that sphere:
//
//              +Z
//            ▁▁▁▁▁▁▁            ┐ the cap, of height 1 − cos θ
//         ╱─────┼─────╲         ┘
//       ╱  ╲    │    ╱  ╲
//      │     ╲  │ θ╱     │
//      │       ╲│╱       │
//      │        ●        │
//
// The area of the cap is the solid angle of the cone, in steradians
// (include/umbra/render/backend/density/density.h). Slices of a sphere that are
// equally thick have equal areas, and a slice of thickness T has the area 2π T
// (include/umbra/render/backend/light/shape_sampling.h). So:
//
// 1. A random number u picks how far below the top of the cap the direction
//    lies, evenly: u (1 − cos θ). The direction's own angle θ' to the axis then
//    has the cosine 1 minus that.
// 2. A second random number v picks the angle around the axis, evenly.
// 3. The cap has the area 2π (1 − cos θ), and the directions fall evenly on it.
//    So their density is 1 over that area.
//
// As formulas:
//
//   cos θ' = 1 − u (1 − cos θ),   φ = 2π v
//   p(ω) = 1 / (2π (1 − cos θ))   per steradian, inside the cone
//
// For the sun, 1 − cos θ is 1.1 · 10⁻⁵, and p is 1.5 · 10⁴ per steradian. The
// density is that high because all the directions fall on a tiny patch.
//
// A distant light of angle 0 is a delta. It lies in one direction, and has no
// density (include/umbra/render/backend/density/sampled_density.h). A ray that
// leaves the scene never sees it.
//
// A dome. A dome of one color looks the same in every direction. So the cap is
// the whole sphere, of height 2 and area 4π:
//
//   p(ω) = 1 / (4π)   per steradian
//
// That is 0.08. A surface sees only half of the sky, so half of the directions
// lie behind it, and give nothing. The directions that the surface's BSDF draws
// make up for that half, through multiple importance sampling
// (include/umbra/render/backend/density/mis_weight.h).
//
// Shadow rays. A shadow ray looks for anything that blocks the light. It needs
// an end, and an infinite emitter has none. So the ray ends at a point beyond
// everything in the scene. All surfaces lie in a sphere of center c and radius
// R. From a point x, no surface is farther than |x − c| + R: the way to the
// center, and then to the rim. The ray goes twice as far, plus 1 m:
//
//   distance = 2 (|x − c| + R) + 1 m
//
// For a point 1 m from the center of a sphere of 2 m, that is 7 m. The 1 m
// keeps the distance above 0 in a scene with no surface.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering",
//   4th edition, MIT Press, 2023, sections A.5.2 and A.5.4: uniform sampling
//   of the sphere and of a cone of directions.

#pragma once

#include <cmath>
#include <numbers>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::light {

// A density of directions in the world.
using DirectionDensity = density::SolidAngleDensity<base::math::World>;

// Returns the direction toward a distant light placed by `to_world`: its own
// +Z, in the world.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Directionf<base::math::World>
TowardDistant(const Placement& to_world) UMBRA_NONBLOCKING {
  return base::math::Normalized(
             to_world(base::math::Vectorf<base::math::Light>(0.0F, 0.0F, 1.0F)))
      .direction;
}

// Returns the point along `direction` from `from` that lies beyond every
// surface within `scene` (see the file's description).
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Pointf<base::math::World>
BeyondScene(const SceneSphere& scene,
            const base::math::Pointf<base::math::World>& from,
            const base::math::Directionf<base::math::World>& direction)
    UMBRA_NONBLOCKING {
  const float to_center = base::math::Normalized(from - scene.center).length;
  const base::quantity::Meters<float> distance(
      (2.0F * (to_center + scene.radius.Value())) + 1.0F);
  return from + (distance * direction);
}

// A direction drawn toward an infinite emitter.
struct InfiniteSample {
  // The direction, toward the emitter.
  base::math::Directionf<base::math::World> direction;
  // Its density per steradian, without the choice of the emitter.
  DirectionDensity density;
};

// Returns a direction drawn at `uniform` toward `emitter`, placed by
// `to_world`. The emitter is a dome, or a distant light of angle above 0.
UMBRA_HOST_DEVICE [[nodiscard]] inline InfiniteSample SampleInfinite(
    const Emitter& emitter, const Placement& to_world,
    const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler draws its numbers from the unit square");
  UMBRA_EXPECTS(
      emitter.kind == EmitterKind::kDome ||
          (emitter.kind == EmitterKind::kDistant && emitter.spread > 0.0F),
      "a delta has no direction to draw but its own");
  const bool dome = emitter.kind == EmitterKind::kDome;
  // The height of the cap: 1 − cos θ for the cone, or 2 for a dome, whose cap
  // is the whole sphere.
  const float spread = dome ? 2.0F : emitter.spread;
  const float below_axis = uniform.x() * spread;
  const float sine =
      std::sqrt(std::fmax(0.0F, below_axis * (2.0F - below_axis)));
  const base::quantity::Radians<float> around(2.0F * std::numbers::pi_v<float> *
                                              uniform.y());
  const base::math::Vectorf<base::math::World> axis =
      dome ? base::math::Vectorf<base::math::World>(0.0F, 0.0F, 1.0F)
           : TowardDistant(to_world).AsVector();
  return {
      .direction = base::math::AboutAxis(
          axis, base::math::Vectorf<base::math::World>(
                    sine * base::math::Cos(around),
                    sine * base::math::Sin(around), 1.0F - below_axis)),
      .density =
          DirectionDensity(1.0F / (2.0F * std::numbers::pi_v<float> * spread)),
  };
}

// Whether `direction` lies within the cone of `emitter`, an infinite emitter
// placed by `to_world`. Every direction lies within a dome's.
UMBRA_HOST_DEVICE [[nodiscard]] inline bool IsWithinInfinite(
    const Emitter& emitter, const Placement& to_world,
    const base::math::Directionf<base::math::World>& direction)
    UMBRA_NONBLOCKING {
  if (emitter.kind == EmitterKind::kDome) {
    return true;
  }
  // 1 − cos θ = |ω − a|² / 2, for directions ω and a. The difference of the
  // two directions keeps the digits that 1 − cos θ loses near the axis.
  const base::math::Vectorf<base::math::World> apart =
      direction.AsVector() - TowardDistant(to_world).AsVector();
  return 0.5F * base::math::Dot(apart, apart) <= emitter.spread;
}

// Returns the density per steradian with which SampleInfinite draws
// `direction` toward `emitter`, placed by `to_world`. It is 0 outside a
// distant light's cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline DirectionDensity InfiniteDensity(
    const Emitter& emitter, const Placement& to_world,
    const base::math::Directionf<base::math::World>& direction)
    UMBRA_NONBLOCKING {
  if (!IsWithinInfinite(emitter, to_world, direction)) {
    return {};
  }
  const float spread =
      emitter.kind == EmitterKind::kDome ? 2.0F : emitter.spread;
  return DirectionDensity(1.0F / (2.0F * std::numbers::pi_v<float> * spread));
}

// Returns the radiance that `emitter`, an infinite emitter placed by
// `to_world`, sends back along `direction`, at `wavelengths`. It is 0 outside
// a distant light's cone.
UMBRA_HOST_DEVICE [[nodiscard]] inline spectrum::SampledSpectrum
InfiniteRadiance(const Emitter& emitter, const Placement& to_world,
                 const base::math::Directionf<base::math::World>& direction,
                 const spectrum::PathWavelengths& wavelengths,
                 const spectrum::SpectralTables& tables) UMBRA_NONBLOCKING {
  if (!IsWithinInfinite(emitter, to_world, direction)) {
    return {};
  }
  return SpectrumOf(emitter, wavelengths, tables);
}

}  // namespace umbra::render::backend::light

UMBRA_ASSUME_NONNULL_END
