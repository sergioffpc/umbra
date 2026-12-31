// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The white furnace test: whether a renderer loses light, or makes light out of
// nothing. This file owns the white furnace.
//
// The white furnace. Put objects under a sky that is equally bright in every
// direction, and let every object send back all the light that it receives.
// Then the objects cannot be seen. A point of an object receives the brightness
// of the sky from every direction, and sends the same brightness on. So every
// pixel shows the brightness of the sky, whether it looks at the sky or at an
// object:
//
//     what the scene holds          what the image shows
//
//     ░░░░░░░░░░░░░░░░░░░           ░░░░░░░░░░░░░░░░░░░
//     ░░░░░░╭─────╮░░░░░░           ░░░░░░░░░░░░░░░░░░░
//     ░░░░░░│     │░░░░░░           ░░░░░░░░░░░░░░░░░░░
//     ░░░░░░╰─────╯░░░░░░           ░░░░░░░░░░░░░░░░░░░
//
// Why it is a good test. The right image is known without a renderer, and any
// object that shows is a mistake. A renderer that loses light shows the objects
// darker than the sky. That happens when it ends paths and does not make up for
// them, when a BSDF sends back less than it says, or when a density is off by a
// factor. A renderer that makes light shows them brighter. The scene has
// nothing else, so little else can be at fault.
//
// In symbols. The rendering equation
// (include/umbra/render/backend/integrator/direct_light.h) gives the light L
// that leaves a point x, from the light L_e of the sky and the light that
// arrives. An object gives off no light of its own, and a surface of albedo 1
// sends back all that it gets: ∫ f cos θᵢ dωᵢ = 1. So where the light that
// arrives is L_e from every direction, the light that leaves is
//
//   L(x, ωₒ) = ∫ f(x, ωᵢ, ωₒ) L_e cos θᵢ dωᵢ = L_e
//
// The tolerance. A pixel is the mean of N random samples, so it is a little off
// even when the renderer is right. Hoeffding's inequality says how far off
// chance can take it. It needs one fact alone: the largest value B that one
// sample can have. With no sample outside [0, B], the mean lies farther than ε
// from the right value with a probability of at most
//
//   2 exp(−2 N ε² / B²)
//
// B depends on the renderer:
//
// - B is L_e when every path returns exactly L_e.
// - B is L_e divided by the chance that a path goes on, when Russian roulette
//   ends paths early
//   (include/umbra/render/backend/integrator/path_throughput.h).
//
// An image has m values, its pixels times its channels, and all of them have to
// lie within ε. To keep the chance of a false alarm at α for the whole image,
// each value gets a share of α / m. The ε that gives that share is
//
//   ε = B √(ln(2m / α) / (2N))
//
// For example, 100 values of 2000 samples each, with B = 1 and α = 1%, give
// ε = 0.05. Four times the samples halve it, so more samples make a stricter
// test.
//
// The inequality takes the samples as independent. The renderer's sampler
// spreads its samples more evenly than chance does
// (include/umbra/render/backend/sampler/sampler.h), so the error is smaller,
// not larger. The test fixes the seed of the sampler, so it gives the same
// result on every run.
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

// α: the most often that a renderer without mistakes fails the test, by bad
// luck.
inline constexpr double kFurnaceSignificance = 0.01;

// The rounding of floats that a pixel's mean may carry, as a part of the
// largest value of a sample. A sum of thousands of floats is off by about 10⁻⁵
// of that value.
inline constexpr double kFurnaceRounding = 1e-5;

// An image of a white furnace, and how its pixels were sampled.
struct FurnaceRender {
  // The pixels in order, with `radiance.size()` channels each.
  std::span<const float> pixels;
  // L_e: the radiance of the sky, in each channel.
  std::span<const float> radiance;
  // N: the samples each pixel is the mean of.
  std::uint32_t samples_per_pixel = 1;
  // B: the largest value that one sample of a channel can have.
  double largest_sample = 0.0;
};

// ε: how far a pixel's channel may lie from L_e. The render has `values`
// values, each the mean of `samples_per_pixel` samples of at most
// `largest_sample`. ε is Hoeffding's bound, with kFurnaceSignificance
// shared among the values, plus kFurnaceRounding.
[[nodiscard]] double FurnaceTolerance(std::size_t values,
                                      std::uint32_t samples_per_pixel,
                                      double largest_sample);

// Whether every pixel of `render` shows the radiance of the sky, within
// FurnaceTolerance. A failure says how many values lie outside the tolerance,
// and gives the farthest of them.
[[nodiscard]] ::testing::AssertionResult IsWhiteFurnace(
    const FurnaceRender& render);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
