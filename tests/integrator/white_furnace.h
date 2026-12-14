// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The white furnace test: a closed scene whose every surface reflects all
// the light it receives, under a uniform environment, must look the same
// as the environment from everywhere, at every pixel.
//
// Why it holds. Inside a uniform environment of radiance L_e, where every
// surface has albedo 1, the rendering equation
//
//   L(x, ωₒ) = L_e(x, ωₒ) + ∫ f(x, ωᵢ, ωₒ) L(x, ωᵢ) cos θᵢ dωᵢ
//
// is solved by L = L_e everywhere: a surface of albedo 1 reflects exactly
// what it receives, ∫ f cos θᵢ dωᵢ = 1, so a radiance the same in every
// direction stays so. An integrator that loses energy (a path ended without
// compensation, a lobe that reflects less than its albedo, a density off by
// a factor) renders the furnace darker; one that makes energy renders it
// brighter. The test shows that no energy is lost or made, and its failure
// points at the term that loses it, since the scene has nothing else.
//
// The tolerance. A pixel is the mean of N samples, each a value of the
// estimator in [0, B], B the largest value one sample can take (L_e for an
// estimator whose every path returns exactly L_e; L_e over the survival
// probability where Russian roulette ends paths early). By Hoeffding's
// inequality, a mean of N independent samples in [0, B] lies farther than
// ε from its expectation with probability at most 2 exp(−2 N ε² / B²). For
// m values (pixels times channels) to stay within ε together, with
// probability 1 − α, a union bound asks each to fail with at most α / m:
//
//   ε = B √(ln(2m / α) / (2N)).
//
// It needs no knowledge of the estimator's variance, only its bound, and
// shrinks as 1/√N: the more samples, the stricter the test. The sampler's
// low-discrepancy sequences (include/umbra/sampling/sampler.h) are not
// independent, but spread more evenly than chance, which makes the error
// smaller, not larger; the test fixes its seed, the sampler's, so it is
// reproducible.
//
// Sources:
// - James T. Kajiya, "The Rendering Equation", Computer Graphics 20(4)
//   (Proceedings of SIGGRAPH 86), 1986, doi:10.1145/15886.15902.
// - Wassily Hoeffding, "Probability Inequalities for Sums of Bounded Random
//   Variables", Journal of the American Statistical Association 58(301),
//   1963, doi:10.1080/01621459.1963.10500830; the bound on the deviation of
//   a mean.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based
//   Rendering", 3rd edition, 2016, §14.6 (the furnace test's use in
//   debugging an integrator).

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// The chance that a correct integrator's furnace fails the test.
inline constexpr double kFurnaceSignificance = 0.01;

// The rounding a float mean adds to a pixel, relative to the largest value
// a sample takes: a sum of thousands of floats keeps about 10⁻⁵ of it.
inline constexpr double kFurnaceRounding = 1e-5;

// A furnace's render: the pixels of one var, and how they were sampled.
struct FurnaceRender {
  // The pixels, `radiance.size()` channels each, in order.
  std::span<const float> pixels;
  // The environment's radiance L_e, in each channel.
  std::span<const float> radiance;
  // N: the samples each pixel is the mean of.
  std::uint32_t samples_per_pixel = 1;
  // B: the largest value one sample of a channel can take, the estimator's
  // bound.
  double largest_sample = 0.0;
};

// ε: how far a pixel's channel may lie from L_e, for `values` values of a
// render with `samples_per_pixel` samples each, of at most
// `largest_sample`: Hoeffding's bound at kFurnaceSignificance shared among
// them, and kFurnaceRounding.
[[nodiscard]] double FurnaceTolerance(std::size_t values,
                                      std::uint32_t samples_per_pixel,
                                      double largest_sample);

// Whether every pixel of `render` is the environment's radiance, within
// FurnaceTolerance. A failure says how many values lie outside it, and the
// farthest of them.
[[nodiscard]] ::testing::AssertionResult IsWhiteFurnace(
    const FurnaceRender& render);

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
