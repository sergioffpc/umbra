// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The weight multiple importance sampling (MIS) gives a sample that two
// strategies could have drawn. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). This file owns the
// theory of multiple importance sampling.
//
// The light a surface reflects is an integral over directions of a product:
// the BSDF times the light arriving. Two strategies draw its samples. One
// draws a direction by the BSDF, which follows a glossy lobe but finds a
// small light only by chance; the other draws a point on a light, which
// always finds it but ignores the lobe. Each is bad where the other is
// good, and a bad strategy shows as fireflies: a sample of large
// contribution f that its density p says is rare makes f/p huge.
//
// So both draw, a sample each, and each sample's quotient f/p is multiplied
// by a weight w. The sum of the two estimates,
//
//   ⟨I⟩ = w₁(X₁) f(X₁) / p₁(X₁) + w₂(X₂) f(X₂) / p₂(X₂)
//
// has the expected value ∫ (w₁ + w₂) f, which is the integral if, for every
// sample x that carries something, w₁(x) + w₂(x) = 1, and a strategy that
// cannot draw x weighs 0 there. The balance heuristic (Veach and Guibas
// 1995) takes
//
//   w₁(x) = p₁(x) / (p₁(x) + p₂(x))
//
// so that w₁ f / p₁ = f / (p₁ + p₂): the quotient is small wherever either
// strategy draws often, and the fireflies of one strategy vanish where the
// other covers them. No other weights have a variance lower by more than a
// bounded amount. It compares p₁(x) with p₂(x), which must be the densities
// of one sample in one measure and space: a light's density per unit area
// first becomes one per unit solid angle (ToSolidAngle, in
// include/umbra/sampling/density.h), and MisWeight takes no other.
//
// With four wavelengths, each strategy has four densities for x, one per
// wavelength that might have led the path, and the heuristic runs over all
// eight. The density of strategy s is the mean of its four
// (include/umbra/sampling/spectral_density.h), so
//
//   w₁(x) = Σₖ p₁(x | λₖ) / (Σₖ p₁(x | λₖ) + Σₖ p₂(x | λₖ))
//
// Every wavelength gets that one weight, which the wavelengths together
// decide, and divides its contribution by the mean of the strategy that drew
// the sample (SpectralDensity::Mean): the quotient becomes f over the mean
// of one strategy plus the mean of the other.
//
// At a vertex after the first, the hero has led the whole path before it. So
// each wavelength's density counts in proportion to that wavelength's ratio
// for the path so far (include/umbra/sampling/hero_ratios.h, which owns why):
//
//   w₁(x) = Σₖ rₖ p₁(x | λₖ) / (Σₖ rₖ p₁(x | λₖ) + Σₖ rₖ p₂(x | λₖ))
//
// At the first vertex every rₖ is 1, which gives the weight above.
//
// Two samples are outside the heuristic. A light seen edge on has an
// infinite density and gives nothing: its sample weighs 0, and so does the
// direction that meets the light there. A delta
// (include/umbra/sampling/sampled_density.h) has no density, and no other
// strategy can draw its sample, so its weight is 1 and never comes from
// here.
//
// Source:
// - Eric Veach and Leonidas J. Guibas, "Optimally Combining Sampling
//   Techniques for Monte Carlo Rendering", SIGGRAPH 1995,
//   doi:10.1145/218380.218498; the multi-sample estimator and the balance
//   heuristic, here with one sample per strategy.

#pragma once

#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/scalar.h"
#include "umbra/sampling/hero_ratios.h"
#include "umbra/sampling/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::sampling {

// The weight, per wavelength, of a sample that one strategy drew with the
// densities `drawn` and the other would have drawn with `other`, by the
// balance heuristic over the eight, each counted by its wavelength's ratio of
// `ratios`, those of the path before the sample: within [0, 1], and adding up
// to 1 in every wavelength with the weight the other strategy gives the same
// sample. Both are 0 where either density is infinite, or neither strategy
// draws.
template <typename D>
UMBRA_HOST_DEVICE [[nodiscard]] constexpr SpectralWeight MisWeight(
    const SpectralDensity<D>& drawn, const SpectralDensity<D>& other,
    const HeroRatios& ratios = HeroRatios()) UMBRA_NONBLOCKING {
  const float own = ratios.Mix(drawn).Value();
  const float all = own + ratios.Mix(other).Value();
  const float weight = own > 0.0F && math::IsFinite(all) ? own / all : 0.0F;
  UMBRA_ENSURES(weight <= 1.0F,
                "a strategy's density is at most the sum of the two");
  return SpectralWeight(weight);
}

}  // namespace umbra::sampling

UMBRA_ASSUME_NONNULL_END
