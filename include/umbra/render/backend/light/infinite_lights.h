// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The infinite emitters: distant lights and domes. This file draws a direction
// toward one, gives the density of that direction, and gives the light that a
// ray sees when it leaves the scene. The code is single-source and on the hot
// path, and never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/render/backend/light/emitter.h owns what each emitter sends,
// and its power.
//
// An infinite emitter is farther than anything in the scene. So its light
// depends only on the direction, not on where the shaded point is.
//
// A distant light. The sun is the example: a disk so far that every point of
// the scene sees it in the same direction, and at the same size. The light
// lies toward its own +Z, and fills a cone of half-angle θ about that axis.
// θ is half the light's angular diameter. The sun's is 0.27°. A distant light
// draws a direction uniformly over its cone. A cone of half-angle θ covers
// 2π (1 − cos θ) steradians. So the density is
//
//   p(ω) = 1 / (2π (1 − cos θ))   per steradian, inside the cone
//
// A uniform u gives cos θ' = 1 − u (1 − cos θ), the angle from the axis. The
// band of the sphere between two cosines has an area in proportion to their
// difference. So cos θ' uniform makes the directions uniform. A second uniform
// v gives the angle about the axis, φ = 2π v. For the sun, 1 − cos θ is
// 1.1 · 10⁻⁵, and p is 1.5 · 10⁴ per steradian.
//
// A distant light of angle 0 is a delta. It lies in one direction, and has no
// density (include/umbra/render/backend/density/sampled_density.h). No ray that
// leaves the scene ever meets that one direction.
//
// A dome. A dome of one color looks the same from every direction. It draws a
// direction uniformly over the whole sphere, of 4π steradians:
//
//   p(ω) = 1 / (4π)   per steradian
//
// The height z = 1 − 2u is uniform over [−1, 1]. Archimedes showed that equal
// bands of height cut equal areas from the sphere. So the directions are
// uniform. Half of them lie behind a surface, and light it not. Multiple
// importance sampling gives that half's share to the BSDF's directions.
//
// Shadow rays. A shadow ray tests whether anything blocks the light. For an
// infinite emitter, it ends beyond everything in the scene. Every surface lies
// within the scene's sphere, of center c and radius R. From a point x, the
// distance 2 (|x − c| + R) + 1 m passes the far side of that sphere. The 1 m
// keeps the distance above 0 in a scene with no surface.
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
  // 1 − cos θ' over the cone, or over the whole sphere for a dome.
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
