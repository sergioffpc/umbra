// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The weight of a sample that two strategies could have drawn. This file owns
// multiple importance sampling (MIS), which joins the samples of the two, and
// what a firefly is.
//
// The problem. The light that a surface sends to the camera comes from every
// direction above it. Each direction gives the light that arrives from there,
// times how much of it the surface sends on, its BSDF. umbra estimates the
// total from a few directions, and has two strategies to draw them. Each is
// good where the other is bad:
//
//                        small light, matte surface   wide light, glossy one
//   draw by the BSDF     seldom meets the light       good
//   draw on the light    good                         seldom hits the lobe
//
// The lobe is the bundle of directions into which the surface sends most of its
// light. It is narrow on a glossy surface.
//
// Fireflies. A strategy that seldom draws what matters does not make the image
// evenly noisy. Say that directions drawn by the BSDF meet a small light once
// in 1000 tries. Then 999 estimates find nothing. The one that finds the light
// has to stand for all of them, so it counts 1000 times. That pixel is a
// firefly: a speck far too bright. In the estimate, each sample adds its
// contribution f divided by its density p
// (include/umbra/render/backend/density/density.h). A firefly is a sample of
// large f and small p.
//
// Joining two strategies. So each strategy draws a sample, and umbra adds up
// both. That would count the light twice, so each sample is multiplied by a
// weight w. With X₁ and X₂ the two samples, p₁ and p₂ the densities of the two
// strategies, and w₁ and w₂ their weights, the estimate is
//
//   ⟨I⟩ = w₁(X₁) f(X₁) / p₁(X₁) + w₂(X₂) f(X₂) / p₂(X₂)
//
// When it is right. Take one direction x. Over many tries, the first strategy
// adds w₁(x) of the light from x, and the second one adds w₂(x) of it. So the
// estimate is right on average, or unbiased, on two conditions:
//
// - The two weights of each x that brings light add up to 1.
// - A strategy that cannot draw x has the weight 0 there.
//
// Weights of 1/2 meet the first one, but they leave half of every firefly.
//
// The balance heuristic. A better weight trusts the strategy that is more
// likely to draw the sample. Veach and Guibas (1995) give each strategy its
// share of the two densities:
//
//   w₁(x) = p₁(x) / (p₁(x) + p₂(x))
//
// For example, x brings f = 4, and p₁ = 1 and p₂ = 3. The weights are 1/4 and
// 3/4. If the first strategy draws x, it adds 1/4 · 4/1 = 1. If the second one
// does, it adds 3/4 · 4/3 = 1. Both add f / (p₁ + p₂), whichever drew x.
//
// That is what stops the fireflies. Let f = 100 with p₁ = 0.01 and p₂ = 50.
// Alone, a sample of the first strategy adds 100/0.01 = 10000. Weighed, it adds
// 100/50.01, about 2. The sum of the two densities is small only where both
// strategies seldom draw. No other weights have a variance, a measure of the
// noise, that is lower by more than a bounded amount.
//
// One measure. The weight compares p₁(x) with p₂(x), so the two must be per
// unit of the same thing, in the same space. A light's density per square meter
// first becomes one per steradian (ToSolidAngle, in
// include/umbra/render/backend/density/density.h). MisWeight compiles only for
// two densities of one kind.
//
// Four wavelengths. A path carries four wavelengths, and any of them could have
// led it. So each strategy has four densities for x, and its density is their
// mean (include/umbra/render/backend/density/spectral_density.h). The weight
// compares the two means, so all eight densities take part. The 1/4 of each
// mean cancels:
//
//   w₁(x) = Σₖ p₁(x | λₖ) / (Σₖ p₁(x | λₖ) + Σₖ p₂(x | λₖ))
//
// Here p₁(x | λₖ) is the density with which the first strategy draws x when λₖ
// leads. The four wavelengths share this one weight. Each divides what it
// brings by the mean of the strategy that drew the sample
// (SpectralDensity::Mean). So each adds its f divided by the sum of the two
// means.
//
// Along a path. After the first vertex, the wavelengths are no longer equally
// likely to have led the path so far. So the density of each counts in
// proportion to its hero ratio rₖ
// (include/umbra/render/backend/density/hero_ratios.h):
//
//   w₁(x) = Σₖ rₖ p₁(x | λₖ) / (Σₖ rₖ p₁(x | λₖ) + Σₖ rₖ p₂(x | λₖ))
//
// At the first vertex every rₖ is 1, which gives the weight above.
//
// Two samples do not follow the heuristic:
//
// - A light seen edge on has an infinite density, and gives nothing. Its sample
//   weighs 0, and so does the direction that meets the light there.
// - A delta (include/umbra/render/backend/density/sampled_density.h) has no
//   density, and no other strategy can draw its sample. Its weight is 1, and
//   never comes from here.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
