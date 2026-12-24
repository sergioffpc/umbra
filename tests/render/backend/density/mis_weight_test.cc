// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the weight of include/umbra/render/backend/density/mis_weight.h, which
// joins the samples of two strategies.
//
// The weights add up to 1. The two strategies may draw the same sample. If the
// weights that it gets from the two did not add up to 1, its light would count
// too much or too little. So the tests add them up in every wavelength, for
// many densities, zeros among them. A case worked by hand then shows that the
// weight is the balance heuristic over the eight densities, and not another
// weight that adds up to 1.
//
// The estimate is right on average. One test uses the weight in an estimate of
// an integral over [0, 1] that is known exactly. The densities of the two
// strategies differ from one wavelength to another, and one strategy cannot
// draw a part of the range. The test draws nothing at random. It computes the
// expected value, the mean over endlessly many tries
// (include/umbra/render/backend/density/density.h), from every wavelength that
// may lead and every sample. It must be the integral. Dividing by the density
// of the leading wavelength alone would lose what that wavelength never draws,
// and give less.

#include "umbra/render/backend/density/mis_weight.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"

namespace umbra::render::backend::density {
namespace {

using Directional = SolidAngleDensity<base::math::World>;
using Surface = AreaDensity<base::math::World>;

// Whether MisWeight(drawn, other) compiles.
template <typename Drawn, typename Other>
concept Weighable = requires(const Drawn& drawn, const Other& other) {
  MisWeight(drawn, other);
};

// The densities two strategies give one sample compare only within one
// measure and one space, four by four.
static_assert(
    Weighable<SpectralDensity<Directional>, SpectralDensity<Directional>>);
static_assert(
    !Weighable<SpectralDensity<Directional>, SpectralDensity<Surface>>);
static_assert(
    !Weighable<SpectralDensity<Directional>,
               SpectralDensity<SolidAngleDensity<base::math::Light>>>);
static_assert(!Weighable<Surface, SpectralDensity<Directional>>);
static_assert(!Weighable<Directional, Directional>);

// The densities of the four wavelengths, per steradian.
SpectralDensity<Directional> Densities(const std::array<float, 4>& lanes) {
  return SpectralDensity<Directional>(
      std::array{Directional(lanes.at(0)), Directional(lanes.at(1)),
                 Directional(lanes.at(2)), Directional(lanes.at(3))});
}

// The weight is the strategy's share of the eight densities. Its four add up to
// 6, and the other's to 18, so the weight is 6 / 24 = 0.25.
TEST(MisWeightTest, IsTheShareOfTheEightDensities) {
  const auto drawn = Densities({1.0F, 2.0F, 3.0F, 0.0F});
  const auto other = Densities({4.0F, 0.0F, 6.0F, 8.0F});
  for (const float weight : MisWeight(drawn, other).Lanes()) {
    EXPECT_FLOAT_EQ(weight, 0.25F);
  }
}

// The weights that the two strategies give one sample add up to 1, for every
// pair of four cases. The cases hold equal densities, zeros, and very small and
// very large numbers.
TEST(MisWeightTest, AddsUpToOneInEveryWavelength) {
  const std::array<std::array<float, 4>, 4> cases{{
      {1.0F, 1.0F, 1.0F, 1.0F},
      {0.1F, 7.0F, 0.0F, 30.0F},
      {0.0F, 0.0F, 0.0F, 1e-3F},
      {1e6F, 2e6F, 0.5F, 0.0F},
  }};
  for (const auto& first : cases) {
    for (const auto& second : cases) {
      const SpectralWeight one = MisWeight(Densities(first), Densities(second));
      const SpectralWeight two = MisWeight(Densities(second), Densities(first));
      for (std::size_t lane = 0; lane < one.Lanes().size(); ++lane) {
        EXPECT_FLOAT_EQ(one.Lanes().at(lane) + two.Lanes().at(lane), 1.0F);
      }
    }
  }
}

// A sample only its own strategy can draw weighs 1, and one its strategy
// gives a density of 0 weighs nothing.
TEST(MisWeightTest, IsAllOfItWhereTheOtherCannotDraw) {
  const auto some = Densities({1.0F, 2.0F, 3.0F, 4.0F});
  const auto none = Densities({0.0F, 0.0F, 0.0F, 0.0F});
  EXPECT_EQ(MisWeight(some, none).Lanes(), SpectralWeight(1.0F).Lanes());
  EXPECT_EQ(MisWeight(none, some).Lanes(), SpectralWeight(0.0F).Lanes());
  EXPECT_EQ(MisWeight(none, none).Lanes(), SpectralWeight(0.0F).Lanes());
}

// A light seen edge on gives nothing: its sample, of infinite density,
// weighs 0, not a NaN, and so does the direction that meets it there.
TEST(MisWeightTest, IsZeroForALightSeenEdgeOn) {
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  const auto edge_on = Densities({kInfinity, kInfinity, kInfinity, kInfinity});
  const auto finite = Densities({1.0F, 2.0F, 3.0F, 4.0F});
  EXPECT_EQ(MisWeight(edge_on, finite).Lanes(), SpectralWeight(0.0F).Lanes());
  EXPECT_EQ(MisWeight(finite, edge_on).Lanes(), SpectralWeight(0.0F).Lanes());
  EXPECT_EQ(MisWeight(edge_on, edge_on).Lanes(), SpectralWeight(0.0F).Lanes());
}

// The densities over [0, 1] of the first strategy at `x`, one ramp per
// wavelength, each adding up to 1 over the range: 2x, 2(1 − x), 1 and 2x.
SpectralDensity<Directional> Ramps(float x) {
  return Densities({2.0F * x, 2.0F * (1.0F - x), 1.0F, 2.0F * x});
}

// The densities of the second strategy at `x`. They are uniform over the half
// of [0, 1] that wavelengths 0 and 1 see, and over a quarter for wavelengths 2
// and 3. None draws beyond 1/2.
SpectralDensity<Directional> Halves(float x) {
  const float half = x < 0.5F ? 2.0F : 0.0F;
  const float quarter = x < 0.25F ? 4.0F : 0.0F;
  return Densities({half, half, quarter, quarter});
}

// The two strategies joined give the right value on average, in every
// wavelength. Wavelength `lane` estimates the integral of (lane + 1) x², which
// is (lane + 1)/3. The expected value adds up, over the two strategies, over
// the four wavelengths that may lead, each a quarter of the time, and over the
// samples that each draws.
TEST(MisWeightTest, KeepsTheEstimateOfEveryWavelengthUnbiased) {
  constexpr int kSteps = 1000;
  std::array<double, 4> estimates{};
  for (int step = 0; step < kSteps; ++step) {
    const float x = (static_cast<float>(step) + 0.5F) / kSteps;
    const std::array strategies{Ramps(x), Halves(x)};
    for (std::size_t drawing = 0; drawing < 2; ++drawing) {
      const auto& drawn = strategies.at(drawing);
      const SpectralWeight weight =
          MisWeight(drawn, strategies.at(1 - drawing));
      for (const Directional leading : drawn.Lanes()) {
        if (leading == Directional()) {
          continue;
        }
        for (std::size_t lane = 0; lane < estimates.size(); ++lane) {
          const float value = static_cast<float>(lane + 1) * x * x;
          estimates.at(lane) += static_cast<double>(
              0.25F * leading.Value() * weight.Lanes().at(lane) *
              (value / drawn.Mean()) / kSteps);
        }
      }
    }
  }
  for (std::size_t lane = 0; lane < estimates.size(); ++lane) {
    EXPECT_NEAR(estimates.at(lane), static_cast<double>(lane + 1) / 3.0, 1e-4);
  }
}

}  // namespace
}  // namespace umbra::render::backend::density
