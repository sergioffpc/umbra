// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the white furnace test itself (see white_furnace.h). They run it on
// images made here, whose answer is known:
//
// - An exact image passes.
// - A noisy image passes, when its samples are random values between 0 and B
//   whose mean is the radiance of the sky.
// - Images that lose or make light fail, even by 2 percent.
//
// The tests also check the tolerance against its formula, worked by hand.

#include "white_furnace.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "seeded_uniforms.h"

namespace umbra::render::backend::integrator::testing {
namespace {

// The radiance L_e of the sky, in three channels.
constexpr std::array kRadiance = {0.5F, 1.0F, 2.0F};
// The pixels of a render: 32 × 32.
constexpr std::size_t kPixels = 32 * 32;

// An image of a furnace whose every path plays Russian roulette, with
// `samples` samples per pixel. A path goes on with the chance q, `survival`.
// It then returns L_e / q, and otherwise 0. So the samples have the right
// mean, q · L_e / q = L_e, and the largest value is B = L_e / q.
std::vector<float> RouletteRender(std::uint32_t samples, float survival) {
  SeededUniforms uniforms;
  std::vector<float> pixels;
  pixels.reserve(kPixels * kRadiance.size());
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    for (const float radiance : kRadiance) {
      double sum = 0.0;
      for (std::uint32_t sample = 0; sample < samples; ++sample) {
        sum += uniforms.Next().Value() < survival
                   ? static_cast<double>(radiance / survival)
                   : 0.0;
      }
      pixels.push_back(static_cast<float>(sum / samples));
    }
  }
  return pixels;
}

// The image whose every pixel is `scale` times L_e, without noise.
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

// The tolerance is Hoeffding's bound plus the rounding:
//
//   ε = B √(ln(2m / α) / (2N)) + rounding
//
// For m = 100, α = 0.01, N = 2000 and B = 1, the bound is
// √(ln(20000) / 4000) = 0.049758.
TEST(FurnaceToleranceTest, IsHoeffdingsBound) {
  EXPECT_NEAR(FurnaceTolerance(100, 2000, 1.0), 0.049758 + kFurnaceRounding,
              1e-5);
  // Four times the samples halve the bound.
  EXPECT_NEAR(FurnaceTolerance(100, 8000, 1.0) - kFurnaceRounding,
              0.5 * (FurnaceTolerance(100, 2000, 1.0) - kFurnaceRounding),
              1e-12);
}

// The test passes a render that returns L_e exactly at every pixel, from
// one sample per pixel.
TEST(IsWhiteFurnaceTest, PassesTheExactRender) {
  const std::vector<float> pixels = ExactRender(1.0F);
  EXPECT_TRUE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1,
      .largest_sample = 2.0,
  }));
}

// The test passes a noisy image whose samples have the right mean. The case is
// Russian roulette with a chance of 0.5 to go on, at 1024 samples per pixel.
// Its largest sample is 2 L_e, which is 4 for the brightest channel.
TEST(IsWhiteFurnaceTest, PassesAnUnbiasedNoisyRender) {
  const std::vector<float> pixels = RouletteRender(1024, 0.5F);
  EXPECT_TRUE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1024,
      .largest_sample = 4.0,
  }));
}

// The test fails an image that loses light. The case loses 2 % of it, as a
// surface that sends back 98 % would.
TEST(IsWhiteFurnaceTest, FailsARenderThatLosesEnergy) {
  const std::vector<float> pixels = ExactRender(0.98F);
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1000000,
      .largest_sample = 2.0,
  }));
}

// The test also fails an image that makes light. The case has 2 % too much.
TEST(IsWhiteFurnaceTest, FailsARenderThatMakesEnergy) {
  const std::vector<float> pixels = ExactRender(1.02F);
  EXPECT_FALSE(IsWhiteFurnace({
      .pixels = pixels,
      .radiance = kRadiance,
      .samples_per_pixel = 1000000,
      .largest_sample = 2.0,
  }));
}

// The test fails the mistake that a furnace test exists for: Russian roulette
// that ends paths, and does not make up for them. With a chance of 0.5 to go
// on, the image is half as bright as the sky.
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

// A pixel that is not a number is never within the tolerance. The case
// sets the last channel of an exact render to NaN.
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
}  // namespace umbra::render::backend::integrator::testing
