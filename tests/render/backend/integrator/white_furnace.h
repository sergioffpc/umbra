// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The white furnace test. A closed scene sits under a uniform environment,
// and every surface reflects all the light it receives. Then every pixel
// must look the same as the environment.
//
// Why it holds. Take a uniform environment of radiance L_e, and give every
// surface albedo 1. L = L_e everywhere then solves the rendering equation
// (include/umbra/render/backend/integrator/direct_light.h):
//
//   L(x, ωₒ) = L_e(x, ωₒ) + ∫ f(x, ωᵢ, ωₒ) L(x, ωᵢ) cos θᵢ dωᵢ
//
// A surface of albedo 1 reflects exactly what it receives:
// ∫ f cos θᵢ dωᵢ = 1. So a radiance that is the same in every direction
// stays the same.
//
// An integrator that loses energy renders the furnace darker. A path ended
// without compensation loses energy, and so do a lobe that reflects less
// than its albedo and a density off by a factor. An integrator that makes
// energy renders the furnace brighter. The test shows that no energy is
// lost or made. The scene has nothing else, so a failure points at the
// term that loses the energy.
//
// The tolerance. A pixel is the mean of N samples. Each sample is a value
// of the estimator in [0, B], with B the largest value one sample can take:
//
// - B = L_e for an estimator whose every path returns exactly L_e;
// - B = L_e over the survival probability, where Russian roulette ends
//   paths early.
//
// Hoeffding's inequality bounds how far a mean strays. A mean of N
// independent samples in [0, B] lies farther than ε from its expectation
// with probability at most 2 exp(−2 N ε² / B²). The render has m values,
// pixels times channels. For all m to stay within ε with probability 1 − α,
// a union bound asks each to fail with probability at most α / m:
//
//   ε = B √(ln(2m / α) / (2N))
//
// The bound needs only the estimator's bound B, not its variance. ε shrinks
// as 1/√N, so more samples make a stricter test. The sampler's
// low-discrepancy sequences (include/umbra/render/backend/sampler/sampler.h)
// are not independent. They spread more evenly than chance, which makes the
// error smaller, not larger. The test fixes the sampler's seed, so the test is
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

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// α: the probability that a correct integrator's furnace fails the test.
inline constexpr double kFurnaceSignificance = 0.01;

// The rounding that a float mean adds to a pixel, relative to the largest
// value a sample takes. A sum of thousands of floats keeps about 10⁻⁵ of
// that value.
inline constexpr double kFurnaceRounding = 1e-5;

// A furnace's render: the pixels of one render var, and how they were
// sampled.
struct FurnaceRender {
  // The pixels in order, with `radiance.size()` channels each.
  std::span<const float> pixels;
  // The environment's radiance L_e, in each channel.
  std::span<const float> radiance;
  // N: the samples each pixel is the mean of.
  std::uint32_t samples_per_pixel = 1;
  // B: the estimator's bound, the largest value one sample of a channel can
  // take.
  double largest_sample = 0.0;
};

// ε: how far a pixel's channel may lie from L_e. The render has `values`
// values, each the mean of `samples_per_pixel` samples of at most
// `largest_sample`. ε is Hoeffding's bound, with kFurnaceSignificance
// shared among the values, plus kFurnaceRounding.
[[nodiscard]] double FurnaceTolerance(std::size_t values,
                                      std::uint32_t samples_per_pixel,
                                      double largest_sample);

// Whether every pixel of `render` is the environment's radiance, within
// FurnaceTolerance. A failure says how many values lie outside it, and the
// farthest of them.
[[nodiscard]] ::testing::AssertionResult IsWhiteFurnace(
    const FurnaceRender& render);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
