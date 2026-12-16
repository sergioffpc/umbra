// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the wavelengths of a path (see
// include/umbra/spectrum/wavelengths.h): each lies within the visible range,
// the four a quarter of it apart, and each is distributed as the density it
// comes with says, which is what makes dividing by that density right.

#include "umbra/spectrum/wavelengths.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "umbra/core/quantity.h"
#include "umbra/sampling/spectral_density.h"

namespace umbra::spectrum {
namespace {

// Evenly spaced uniforms over [0, 1], both ends included.
constexpr int kSteps = 4096;

// The `step`-th of them.
float UniformAt(int step) {
  return static_cast<float>(step) / static_cast<float>(kSteps);
}

TEST(SampleWavelengthsTest, StaysWithinTheVisibleRange) {
  for (int step = 0; step <= kSteps; ++step) {
    for (const core::Nanometers<float> wavelength :
         SampleWavelengths(UniformAt(step)).lanes) {
      EXPECT_GE(wavelength, kShortestWavelength) << "step " << step;
      EXPECT_LT(wavelength, kLongestWavelength) << "step " << step;
    }
  }
}

// Sorted, the four are a quarter of the range apart, to the rounding of
// float at 830 nm, whatever the hero: one in each quarter.
TEST(SampleWavelengthsTest, SpreadsTheFourAQuarterOfTheRangeApart) {
  constexpr float kRounding = 1e-3F;
  for (int step = 0; step <= kSteps; ++step) {
    auto lanes = SampleWavelengths(UniformAt(step)).lanes;
    std::ranges::sort(lanes);
    for (std::size_t lane = 1; lane < lanes.size(); ++lane) {
      EXPECT_NEAR((lanes.at(lane) - lanes.at(lane - 1)).Value(),
                  kVisibleRange.Value() / 4.0F, kRounding)
          << "step " << step << ", lane " << lane;
    }
  }
}

TEST(SampleWavelengthsTest, LeadsWithTheHeroAtItsFractionOfTheRange) {
  EXPECT_EQ(SampleWavelengths(0.0F).lanes.front(), kShortestWavelength);
  EXPECT_FLOAT_EQ(SampleWavelengths(0.5F).lanes.front().Value(), 595.0F);
}

// Each lane's share of evenly spaced uniforms that falls within an interval
// of the range is the integral of its density over it. An interval [a, b)
// holds the share of kSteps steps to one step at each of its ends, and to
// two more where the wrap cuts it.
TEST(SampleWavelengthsTest, FollowsItsDensity) {
  constexpr int kBins = 10;
  constexpr float kTolerance = 4.0F / static_cast<float>(kSteps);
  const float width = kVisibleRange.Value() / static_cast<float>(kBins);
  std::array<std::array<int, kBins>, sampling::kPathWavelengths> counts{};
  for (int step = 0; step < kSteps; ++step) {
    const PathWavelengths path = SampleWavelengths(UniformAt(step));
    for (std::size_t lane = 0; lane < counts.size(); ++lane) {
      const float offset =
          (path.lanes.at(lane) - kShortestWavelength).Value() / width;
      ++counts.at(lane).at(static_cast<std::size_t>(std::floor(offset)));
    }
  }
  const PathWavelengths path = SampleWavelengths(0.0F);
  for (std::size_t lane = 0; lane < counts.size(); ++lane) {
    const float expected = path.densities.at(lane).Value() * width;
    for (const int count : counts.at(lane)) {
      EXPECT_NEAR(static_cast<float>(count) / static_cast<float>(kSteps),
                  expected, kTolerance)
          << "lane " << lane;
    }
  }
}

// The density of a uniform draw integrates to 1 over the range.
TEST(SampleWavelengthsTest, HasADensityThatIntegratesToOne) {
  for (const sampling::WavelengthDensity density :
       SampleWavelengths(0.25F).densities) {
    EXPECT_FLOAT_EQ(density.Value() * kVisibleRange.Value(), 1.0F);
  }
}

#ifndef NDEBUG

TEST(SampleWavelengthsDeathTest, AbortsOnAUniformOutsideTheUnitInterval) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(SampleWavelengths(1.5F)),
               "fatal: invariant broken: precondition");
}

#endif

}  // namespace
}  // namespace umbra::spectrum
