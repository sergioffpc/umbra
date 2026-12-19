// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the ratios of include/umbra/render/backend/density/hero_ratios.h.
//
// - The example of the file's description, worked by hand.
// - The hero's ratio stays 1. A ratio too large for a float stays finite. A
//   wavelength of ratio 0 adds nothing to a mix, even of infinite density.
// - A path of two vertices:
//   - The hero draws the first vertex, by a density that depends on the
//     wavelength.
//   - Two strategies draw the second vertex, weighed by MIS.
//
//   The estimator's expected value is the integral. That value runs over the
//   four wavelengths that may lead, and over every sample. Dividing each vertex
//   by the mean of its own densities gives another number. The difference is
//   the bias the ratios remove. The midpoint rule takes both sums.

#include "umbra/render/backend/density/hero_ratios.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/mis_weight.h"
#include "umbra/render/backend/density/spectral_density.h"

namespace umbra::render::backend::density {
namespace {

using Directional = SolidAngleDensity<base::math::World>;
using Densities = SpectralDensity<Directional>;

// The densities of the four wavelengths, per steradian.
Densities Of(const std::array<float, 4>& lanes) {
  return Densities(
      std::array{Directional(lanes.at(0)), Directional(lanes.at(1)),
                 Directional(lanes.at(2)), Directional(lanes.at(3))});
}

TEST(HeroRatiosTest, StartAtOne) {
  EXPECT_EQ(HeroRatios().Lanes(), (std::array{1.0F, 1.0F, 1.0F, 1.0F}));
  EXPECT_FLOAT_EQ(HeroRatios().Mean(), 1.0F);
  const Densities drawn = Of({1.0F, 2.0F, 3.0F, 4.0F});
  EXPECT_EQ(HeroRatios().Mix(drawn), drawn.Mean());
}

// Two vertices of densities (2, 1, 2, 1): the path's density is 2.5, where the
// product of the means is 2.25.
TEST(HeroRatiosTest, MatchTheWorkedExample) {
  const Densities drawn = Of({2.0F, 1.0F, 2.0F, 1.0F});
  const HeroRatios once = HeroRatios().After(drawn);
  EXPECT_EQ(once.Lanes(), (std::array{1.0F, 0.5F, 1.0F, 0.5F}));
  const HeroRatios twice = once.After(drawn);
  EXPECT_EQ(twice.Lanes(), (std::array{1.0F, 0.25F, 1.0F, 0.25F}));
  EXPECT_FLOAT_EQ(2.0F * 2.0F * twice.Mean(), 2.5F);
  // The second vertex mixed with the ratios of the first: 2.5 over the hero's
  // density of the first, 2.
  EXPECT_FLOAT_EQ(once.Mix(drawn).Value(), 1.25F);
}

TEST(HeroRatiosTest, StayFinite) {
  constexpr float kHuge = std::numeric_limits<float>::max();
  const Densities steep = Of({1e-30F, 1e30F, 1.0F, 0.0F});
  const HeroRatios after = HeroRatios().After(steep).After(steep);
  EXPECT_EQ(after.Lanes(), (std::array{1.0F, kHuge, kHuge, 0.0F}));
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  const Densities edge_on = Of({1.0F, 1.0F, 1.0F, kInfinity});
  EXPECT_FLOAT_EQ(after.Mix(edge_on).Value(), (1.0F + kHuge + kHuge) / 4.0F);
  EXPECT_EQ(HeroRatios().After(Of({1.0F, 1.0F, 1.0F, 0.0F})).Mix(edge_on),
            Directional(0.75F));
}

// The densities over [0, 1] of the strategy that draws by the BSDF, one ramp
// per wavelength, each of integral 1: 2x, 2(1 − x), 1 and 2x.
std::array<float, 4> Ramps(float x) {
  return {2.0F * x, 2.0F * (1.0F - x), 1.0F, 2.0F * x};
}

// The densities of the strategy that draws by the light: uniform, at every
// wavelength.
std::array<float, 4> Uniform(float /*x*/) { return {1.0F, 1.0F, 1.0F, 1.0F}; }

// `lanes`, read from wavelength `hero` on, as a path led by it holds them.
Densities Led(const std::array<float, 4>& lanes, std::size_t hero) {
  return Of({lanes.at(hero), lanes.at((hero + 1) % 4), lanes.at((hero + 2) % 4),
             lanes.at((hero + 3) % 4)});
}

// How a path's two vertices are divided by their densities.
enum class Division : std::uint8_t {
  // By the hero at each vertex, and by the ratios.
  kRatios,
  // By the mean of each vertex's own densities.
  kMeans,
};

// The expected value of the estimate of the integral of (w + 1) x y² over
// [0, 1]², for wavelength w. The value runs over the hero and the samples. The
// ramps draw x. Either strategy draws y, weighed by MIS.
std::array<double, 4> Expected(Division division) {
  constexpr int kSteps = 400;
  constexpr float kStep = 1.0F / kSteps;
  std::array<double, 4> sums{};
  for (int first = 0; first < kSteps; ++first) {
    const float x = (static_cast<float>(first) + 0.5F) * kStep;
    for (int second = 0; second < kSteps; ++second) {
      const float y = (static_cast<float>(second) + 0.5F) * kStep;
      for (std::size_t hero = 0; hero < 4; ++hero) {
        const Densities at_x = Led(Ramps(x), hero);
        const float drawn_x = std::get<0>(at_x.Lanes()).Value();
        if (drawn_x == 0.0F) {
          continue;
        }
        const HeroRatios ratios = division == Division::kRatios
                                      ? HeroRatios().After(at_x)
                                      : HeroRatios();
        const float divisor_x =
            division == Division::kRatios ? drawn_x : at_x.Mean().Value();
        const std::array strategies{Led(Ramps(y), hero), Led(Uniform(y), hero)};
        for (std::size_t drawing = 0; drawing < 2; ++drawing) {
          const Densities& at_y = strategies.at(drawing);
          const float drawn_y = std::get<0>(at_y.Lanes()).Value();
          const float weight = std::get<0>(
              MisWeight(at_y, strategies.at(1 - drawing), ratios).Lanes());
          const float divisor = divisor_x * ratios.Mix(at_y).Value();
          for (std::size_t lane = 0; lane < 4; ++lane) {
            const auto wavelength = static_cast<float>((hero + lane) % 4);
            const float value = (wavelength + 1.0F) * x * y * y;
            // The hero is one of four, and draws x and y with its densities.
            sums.at((hero + lane) % 4) +=
                static_cast<double>(0.25F * drawn_x * drawn_y * weight * value /
                                    divisor * kStep * kStep);
          }
        }
      }
    }
  }
  return sums;
}

TEST(HeroRatiosTest, KeepATwoVertexEstimateUnbiased) {
  const std::array<double, 4> ratios = Expected(Division::kRatios);
  const std::array<double, 4> means = Expected(Division::kMeans);
  for (std::size_t wavelength = 0; wavelength < 4; ++wavelength) {
    const double integral = static_cast<double>(wavelength + 1) / 6.0;
    EXPECT_NEAR(ratios.at(wavelength), integral, 1e-4 * integral);
    // The means are off by far more than the rule's error.
    EXPECT_GT(std::abs(means.at(wavelength) - integral), 1e-2 * integral);
  }
}

}  // namespace
}  // namespace umbra::render::backend::density
