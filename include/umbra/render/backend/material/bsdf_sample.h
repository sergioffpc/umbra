// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A BsdfSample is a direction that a BSDF draws for a path, with what the path
// needs to go on along it. This file owns what sampling a BSDF is.
//
// The problem. A path is the chain of rays that one sample follows from the
// camera, from one surface to the next
// (include/umbra/render/backend/integrator/indirect_light.h). At each surface
// it has to find how much light the surface sends back along the path. That
// light may come from every direction, and there are infinitely many. The path
// cannot look along them all. It looks along one:
//
//                normal
//                  ▲
//     ωₒ ◀╲        │        ╱▶ ωᵢ
//           ╲      │      ╱
//             ╲    │ θᵢ ╱
//               ╲  │  ╱
//                 ╲│╱
//      ────────────●────────────  the surface
//
// ωₒ is the direction back along the path, toward the camera. ωᵢ is the
// direction that the path goes on along, to see what light arrives from there.
// θᵢ is the angle between ωᵢ and the normal, which points straight away from
// the surface (include/umbra/base/math/values.h).
//
// One direction for all. The path draws ωᵢ at random, and lets it stand for all
// the others. For that to be right on average, a direction that is seldom drawn
// has to count for more. So the path divides the light that it finds by how
// likely the draw was. For example, let light come from only two directions.
// The surface sends back 6 from A and 2 from B, which is 8 in all:
//
//   chance of A and B    drawing A      drawing B      average
//   ½ and ½              6 / ½ = 12     2 / ½ = 4      8
//   ¾ and ¼              6 / ¾ = 8      2 / ¼ = 8      8
//
// The average over many paths is 8 in both rows, as it should be. But in the
// first row each path is wrong by 4, and those errors are the noise in an
// image. In the second row no path is wrong. A is drawn three times as often as
// B because it sends back three times as much.
//
// That is the aim of sampling a BSDF: to draw a direction more often where the
// surface sends back more of the light. Any other choice also gives the right
// average, as long as it can draw every direction that the surface sends light
// back from. But a choice that follows the surface badly gives more noise.
// include/umbra/render/backend/sampler/sampler.h explains such estimates in
// general, and importance sampling, the name of this idea.
//
// What a BSDF knows. A BSDF says how much of the light that arrives from one
// direction leaves in another
// (include/umbra/render/frontend/delegate/material.h). It does not know how
// much light arrives. So it draws by its own part alone, and the noise that is
// left comes from the light. Each BSDF draws in a way of its own. A matte
// surface, for instance, draws ωᵢ in proportion to the cosine of θᵢ
// (include/umbra/render/backend/material/lambert.h).
//
// The formula. Directions are not two but infinitely many. How likely a draw is
// then takes a density, per steradian
// (include/umbra/render/backend/density/density.h). The estimate of one path is
//
//   f(ωᵢ, ωₒ) Lᵢ(ωᵢ) |cos θᵢ| / p(ωᵢ)
//
// - f is the BSDF, per steradian.
// - Lᵢ is the radiance that arrives from ωᵢ: the light that one ray carries
//   (include/umbra/render/frontend/delegate/light.h).
// - |cos θᵢ| makes slanted light count less, since it spreads over more surface
//   (include/umbra/render/backend/integrator/direct_light.h).
// - p is the density with which the BSDF draws ωᵢ.
//
// The BSDF gives f, |cos θᵢ| and p, which a BsdfSample holds beside ωᵢ. The
// path finds Lᵢ as it goes on.
//
// Four wavelengths. A path carries four wavelengths of light, and draws one
// direction for all of them. One of the four, the hero, leads the draw. The
// sample holds the density with which each of the four would have drawn ωᵢ
// (include/umbra/render/backend/density/spectral_density.h).
//
// Mirrors. A perfect mirror sends the light toward ωₒ from one direction only,
// so there is nothing to choose, and no density. Its sample has a delta instead
// (include/umbra/render/backend/density/sampled_density.h).
//
// The code is single-source (include/umbra/base/core/single_source.h). It runs
// on the hot path, and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::material {

// A direction that a BSDF drew, in the coordinate space `Space`, and what a
// path needs to go on along it.
template <typename Space>
struct BsdfSample {
  // ωᵢ, a unit vector that points toward where the light comes from. The
  // path goes on along it.
  base::math::Directionf<Space> incoming;
  // f(ωᵢ, ωₒ) per steradian, at each of the four wavelengths. Each value is
  // finite and not negative.
  spectrum::SampledSpectrum value;
  // |cos θᵢ|, the absolute cosine of the angle between ωᵢ and the normal.
  // It lies in [0, 1].
  float cosine = 0.0F;
  // The density of ωᵢ per steradian at each wavelength, or a delta. The
  // hero wavelength's density is above 0, since the hero wavelength drew ωᵢ.
  density::SampledDensity<density::SolidAngleDensity<Space>> density;
};

}  // namespace umbra::render::backend::material

UMBRA_ASSUME_NONNULL_END
