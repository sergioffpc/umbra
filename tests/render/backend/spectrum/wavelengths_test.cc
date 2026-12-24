// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the wavelengths of a path (see
// include/umbra/render/backend/spectrum/wavelengths.h).
//
// Each wavelength lies within the visible range, and the four lie a quarter of
// the range apart. The tests also check that the wavelengths fall as thickly as
// their density says. Light is divided by that density, so a density that did
// not match the draw would make every image too bright or too dark.

#include "umbra/render/backend/spectrum/wavelengths.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/spectral_density.h"

namespace umbra::render::backend::spectrum {
namespace {

// Evenly spaced uniforms over [0, 1], both ends included.
constexpr int kSteps = 4096;

// The `step`-th uniform.
float UniformAt(int step) {
  return static_cast<float>(step) / static_cast<float>(kSteps);
}

// No wavelength leaves the visible range, whatever the uniform. A uniform of 1
// is tried too, since rounding may give one.
TEST(SampleWavelengthsTest, StaysWithinTheVisibleRange) {
  for (int step = 0; step <= kSteps; ++step) {
    for (const base::quantity::Nanometers<float> wavelength :
         SampleWavelengths(UniformAt(step)).lanes) {
      EXPECT_GE(wavelength, kShortestWavelength) << "step " << step;
      EXPECT_LT(wavelength, kLongestWavelength) << "step " << step;
    }
  }
}

// The four wavelengths are spread over the whole range, wherever the hero
// falls. Sorted, each lies a quarter of the range after the one before, to
// float's rounding at 830 nm.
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

// The hero comes first, at the fraction of the range that the uniform says: 0
// is the start of the range, and 0.5 its middle, 595 nm.
TEST(SampleWavelengthsTest, LeadsWithTheHeroAtItsFractionOfTheRange) {
  EXPECT_EQ(SampleWavelengths(0.0F).lanes.front(), kShortestWavelength);
  EXPECT_FLOAT_EQ(SampleWavelengths(0.5F).lanes.front().Value(), 595.0F);
}

// Each wavelength falls as thickly as its density says. The test cuts the range
// into 10 equal intervals, and draws from evenly spaced uniforms. The share of
// the draws that falls into an interval has to be the density times the
// interval's width, which is 1/10. The count may differ by a draw at each end
// of the interval, and by two more where the wrap cuts it.
TEST(SampleWavelengthsTest, FollowsItsDensity) {
  constexpr int kBins = 10;
  constexpr float kTolerance = 4.0F / static_cast<float>(kSteps);
  const float width = kVisibleRange.Value() / static_cast<float>(kBins);
  std::array<std::array<int, kBins>, density::kPathWavelengths> counts{};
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

// The density adds up to 1 over the range, since every draw falls somewhere in
// it. An even density adds up to its value times the width of the range.
TEST(SampleWavelengthsTest, HasADensityThatIntegratesToOne) {
  for (const density::WavelengthDensity density :
       SampleWavelengths(0.25F).densities) {
    EXPECT_FLOAT_EQ(density.Value() * kVisibleRange.Value(), 1.0F);
  }
}

#ifndef NDEBUG

// A uniform lies in [0, 1]. A debug build stops at 1.5, which would place the
// hero outside the range.
TEST(SampleWavelengthsDeathTest, AbortsOnAUniformOutsideTheUnitInterval) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(SampleWavelengths(1.5F)),
               "fatal: invariant broken: precondition");
}

#endif

}  // namespace
}  // namespace umbra::render::backend::spectrum
