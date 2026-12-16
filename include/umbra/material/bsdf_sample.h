// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A direction drawn by a BSDF, and what a path needs to go on along it.
// Single-source, on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns what
// sampling a BSDF means.
//
// A path that leaves a surface needs a direction to go on in. The light a
// surface sends toward the camera is an integral over the directions light
// arrives from (include/umbra/integrator/direct_light.h). A path estimates it
// from one direction ωᵢ, drawn at random with a density p(ωᵢ):
//
//   f(ωᵢ, ωₒ) L_i(ωᵢ) |cos θᵢ| / p(ωᵢ)
//
// Any density that is above 0 wherever f is gives the right mean. The noise is
// least where p follows f |cos θᵢ|, so each BSDF draws its own directions. That
// is importance sampling.
//
// A BSDF draws for the hero wavelength of the path, and says the density each
// of the path's four wavelengths would have drawn the direction with
// (include/umbra/sampling/spectral_density.h). A perfect mirror draws one
// direction only, which has no density: a delta
// (include/umbra/sampling/sampled_density.h).

#pragma once

#include "umbra/core/safety.h"
#include "umbra/math/direction.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/sampled_density.h"
#include "umbra/spectrum/sampled_spectrum.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::material {

// A direction a BSDF drew, in the coordinate space `Space`.
template <typename Space>
struct BsdfSample {
  // ωᵢ, toward where the light comes from: where the path goes on.
  math::Directionf<Space> incoming;
  // f(ωᵢ, ωₒ), per steradian, at each wavelength. Finite and not negative.
  spectrum::SampledSpectrum value;
  // |cos θᵢ|, the cosine between ωᵢ and the normal.
  float cosine = 0.0F;
  // The density of ωᵢ at each wavelength, or a delta. The hero's lane is above
  // 0, since the hero drew it.
  sampling::SampledDensity<sampling::SolidAngleDensity<Space>> density;
};

}  // namespace umbra::material

UMBRA_ASSUME_NONNULL_END
