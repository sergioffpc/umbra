// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the white furnace test itself (see white_furnace.h), on renders
// whose answer is known, since no integrator renders a furnace yet: the
// exact render passes; a simulated render whose every sample is a fair
// random value of mean L_e, within the bound B, passes; and renders that
// lose or make energy fail, even by a few percent. Hoeffding's tolerance
// is checked against its formula worked by hand.

#include "white_furnace.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "seeded_uniforms.h"

namespace umbra::integrator::testing {
namespace {

// The environment's radiance, in three channels.
constexpr std::array kRadiance = {0.5F, 1.0F, 2.0F};
// The pixels of a render: 32 × 32.
constexpr std::size_t kPixels = 32 * 32;

// The pixels of a furnace rendered with `samples` samples per pixel by an
// estimator that returns, in each channel, 0 or L_e / q, with q the
// survival probability: Russian roulette on every path, unbiased, of mean
// L_e and of bound L_e / q.
std::vector<float> RouletteRender(std::uint32_t samples, float survival) {
  SeededUniforms uniforms;
  std::vector<float> pixels;
  pixels.reserve(kPixels * kRadiance.size());
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (const float radiance : kRadiance) {
      double sum = 0.0;
      for (std::uint32_t sample = 0; sample < samples; ++sample) {
        sum += uniforms.Next() < survival
                   ? static_cast<double>(radiance / survival)
                   : 0.0;
      }
      pixels.push_back(static_cast<float>(sum / samples));
    }
  }
  return pixels;
}

// The render that returns L_e exactly, at every pixel.
std::vector<float> ExactRender(float scale) {
  std::vector<float> pixels;
  pixels.reserve(kPixels * kRadiance.size());
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (const float radiance : kRadiance) {
      pixels.push_back(scale * radiance);
    }
  }
  return pixels;
}

// ε = B √(ln(2m / α) / (2N)) + rounding: for m = 100, α = 0.01, N = 2000
// and B = 1, √(ln(20000) / 4000) = 0.049758.
TEST(FurnaceToleranceTest, IsHoeffdingsBound) {
  EXPECT_NEAR(FurnaceTolerance(100, 2000, 1.0), 0.049758 + kFurnaceRounding,
              1e-5);
  // Four times the samples halve it.
  EXPECT_NEAR(FurnaceTolerance(100, 8000, 1.0) - kFurnaceRounding,
              0.5 * (FurnaceTolerance(100, 2000, 1.0) - kFurnaceRounding),
              1e-12);
}

TEST(IsWhiteFurnaceTest, PassesTheExactRender) {
  const std::vector<float> pixels = ExactRender(1.0F);
  EXPECT_TRUE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1,
      .largest_sample = 2.0,
  }));
}

// An unbiased estimator of variance, Russian roulette with a survival of
// a half, passes within its bound of 2 L_e.
TEST(IsWhiteFurnaceTest, PassesAnUnbiasedNoisyRender) {
  const std::vector<float> pixels = RouletteRender(1024, 0.5F);
  EXPECT_TRUE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1024,
      .largest_sample = 4.0,
  }));
}

// A render that loses 2 % of the energy, as a lobe whose albedo is 0.98
// would, fails though it is not noisy.
TEST(IsWhiteFurnaceTest, FailsARenderThatLosesEnergy) {
  const std::vector<float> pixels = ExactRender(0.98F);
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1000000,
      .largest_sample = 2.0,
  }));
}

// A render that makes energy fails as one that loses it does.
TEST(IsWhiteFurnaceTest, FailsARenderThatMakesEnergy) {
  const std::vector<float> pixels = ExactRender(1.02F);
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1000000,
      .largest_sample = 2.0,
  }));
}

// Russian roulette that forgets to divide by its survival probability
// renders half the furnace: biased, the error a furnace test exists for.
TEST(IsWhiteFurnaceTest, FailsABiasedRoulette) {
  std::vector<float> pixels = RouletteRender(1024, 0.5F);
  for (float& value : pixels) {
    value *= 0.5F;
  }
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1024,
      .largest_sample = 4.0,
  }));
}

// A pixel that is not a number is never within the tolerance.
TEST(IsWhiteFurnaceTest, FailsANaN) {
  std::vector<float> pixels = ExactRender(1.0F);
  pixels.back() = std::nanf("");
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1,
      .largest_sample = 2.0,
  }));
}

}  // namespace
}  // namespace umbra::integrator::testing
