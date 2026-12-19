// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The weight that multiple importance sampling (MIS) gives a sample two
// strategies could have drawn. The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns the theory
// of multiple importance sampling.
//
// Two strategies draw the samples of the light a surface reflects, and each is
// bad where the other is good. That light is an integral over directions of a
// product: the BSDF times the light arriving. One strategy draws a direction by
// the BSDF. It follows a glossy lobe, but finds a small light only by chance.
// The other strategy draws a point on a light. It always finds the light, but
// ignores the lobe. A bad strategy shows as fireflies. A sample of large
// contribution f, which its density p says is rare, makes f/p huge.
//
// So both strategies draw a sample each, and a weight w multiplies each
// sample's quotient f/p. The sum of the two estimates is
//
//   ⟨I⟩ = w₁(X₁) f(X₁) / p₁(X₁) + w₂(X₂) f(X₂) / p₂(X₂)
//
// Its expected value is ∫ (w₁ + w₂) f. That is the integral if two conditions
// hold. For every sample x that carries something, w₁(x) + w₂(x) = 1. And a
// strategy that cannot draw x weighs 0 there.
//
// The balance heuristic (Veach and Guibas 1995) gives each strategy its share
// of the two densities:
//
//   w₁(x) = p₁(x) / (p₁(x) + p₂(x))
//
// Then w₁ f / p₁ = f / (p₁ + p₂). The quotient is small wherever either
// strategy draws often. So the fireflies of one strategy vanish where the other
// covers them. For example, where p₁ = 1 and p₂ = 3, w₁ = 1/4 and w₂ = 3/4. No
// other weights have a variance lower by more than a bounded amount.
//
// The heuristic compares p₁(x) with p₂(x). They must be the densities of one
// sample, in one measure and space. A light's density per unit area first
// becomes one per unit solid angle (ToSolidAngle, in
// include/umbra/render/backend/density/density.h). MisWeight takes densities of
// no other kind.
//
// A path carries four wavelengths. So each strategy has four densities for x,
// one per wavelength that might have led the path. The heuristic runs over all
// eight. The density of a strategy is the mean of its four
// (include/umbra/render/backend/density/spectral_density.h), so
//
//   w₁(x) = Σₖ p₁(x | λₖ) / (Σₖ p₁(x | λₖ) + Σₖ p₂(x | λₖ))
//
// The wavelengths together decide this one weight, and every wavelength gets
// it. Every wavelength divides its contribution by the mean of the strategy
// that drew the sample (SpectralDensity::Mean). The quotient becomes f over the
// sum of the two strategies' means.
//
// At a vertex after the first, the hero has led the whole path before it. So
// each wavelength's density counts in proportion to that wavelength's ratio for
// the path so far. include/umbra/render/backend/density/hero_ratios.h owns why:
//
//   w₁(x) = Σₖ rₖ p₁(x | λₖ) / (Σₖ rₖ p₁(x | λₖ) + Σₖ rₖ p₂(x | λₖ))
//
// At the first vertex every rₖ is 1, which gives the weight above.
//
// Two samples are outside the heuristic:
//
// - A light seen edge on has an infinite density, and gives nothing. Its sample
//   weighs 0, and so does the direction that meets the light there.
// - A delta (include/umbra/render/backend/density/sampled_density.h) has no
// density, and no
//   other strategy can draw its sample. Its weight is 1, and never comes from
//   here.
//
// Source:
// - Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
//   Techniques for Monte Carlo Rendering", SIGGRAPH 1995,
//   doi:10.1145/218380.218498; the multi-sample estimator and the balance
//   heuristic, here with one sample per strategy.

#pragma once

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/render/backend/density/hero_ratios.h"
#include "umbra/render/backend/density/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::density {

// The weight that the balance heuristic gives a sample, in each wavelength. It
// runs over eight densities: two strategies, four wavelengths each. One
// strategy draws the sample with the densities `drawn`. The other strategy
// would draw it with `other`. Each density counts by its wavelength's ratio in
// `ratios`, the ratios of the path before the sample. The weight lies within
// [0, 1]. In every wavelength, it adds up to 1 with the weight the other
// strategy gives the same sample. Both weights are 0 where either density is
// infinite, or where neither strategy draws.
template <typename D>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SpectralWeight MisWeight(
    const SpectralDensity<D>& drawn, const SpectralDensity<D>& other,
    const HeroRatios& ratios = HeroRatios()) UMBRA_NONBLOCKING {
  const float own = ratios.Mix(drawn).Value();
  const float all = own + ratios.Mix(other).Value();
  const float weight =
      own > 0.0F && base::math::IsFinite(all) ? own / all : 0.0F;
  UMBRA_ENSURES(weight <= 1.0F,
                "a strategy's density is at most the sum of the two");
  return SpectralWeight(weight);
}

}  // namespace umbra::render::backend::density

UMBRA_ASSUME_NONNULL_END
