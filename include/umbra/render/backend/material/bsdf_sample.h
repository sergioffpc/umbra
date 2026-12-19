// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A BsdfSample is a direction that a BSDF draws for a path, with what the
// path needs to go on along it. This file owns what sampling a BSDF means.
// The code is single-source: the CPU and the GPU devices compile the same
// code. It runs on the hot path and does not allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A BSDF says how much of the light that arrives at a surface point from one
// direction leaves it in another
// (include/umbra/render/frontend/delegate/material.h). A path that leaves a
// surface needs a new direction to go on in.
//
// The light that a surface sends toward the camera is an integral over the
// directions that light arrives from. See
// include/umbra/render/backend/integrator/direct_light.h. A path estimates that
// integral from one direction ωᵢ. The path draws ωᵢ at random, with a density
// p(ωᵢ) per steradian. The estimate is
//
//   f(ωᵢ, ωₒ) Lᵢ(ωᵢ) |cos θᵢ| / p(ωᵢ)
//
// Here f is the BSDF, per steradian. Lᵢ is the radiance that arrives along
// ωᵢ. ωₒ points toward the camera. θᵢ is the angle between ωᵢ and the normal.
//
// Any density above 0 wherever f is above 0 gives the right mean. The noise
// is least where p follows f |cos θᵢ|. So each BSDF draws its own
// directions. This is importance sampling. For example, a matte surface
// draws ωᵢ with p = cos θᵢ / π, and then f |cos θᵢ| / p is the same for
// every ωᵢ (include/umbra/render/backend/material/lambert.h).
//
// A path carries four wavelengths, led by the hero wavelength. A BSDF draws
// ωᵢ for the hero wavelength. It then gives the density with which each of
// the four wavelengths would draw ωᵢ. See
// include/umbra/render/backend/density/spectral_density.h.
//
// A perfect mirror draws a single direction, which has no density. It has a
// delta instead (include/umbra/render/backend/density/sampled_density.h).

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
