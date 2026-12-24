// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the step between ACEScg and CIE XYZ, the two ways umbra writes a
// color as three numbers (include/umbra/base/colorimetry/colorimetry.h).
//
// ACEScg is defined by the chromaticities of four colors, that is, by the
// colors without their brightness: its red, green and blue primaries, and its
// white. The step to XYZ is right when each of the four arrives at its own
// chromaticity, and the white at a luminance of 1. No other nine numbers do
// that. The step back is right when it undoes the first.

#include "umbra/base/colorimetry/colorimetry.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>

#include "umbra/base/colorimetry/color.h"

namespace umbra::base::colorimetry {
namespace {

// The rounding of a few float operations on numbers about 1.
constexpr float kRounding = 1e-6F;

// The chromaticities x and y of `light`.
std::array<float, 2> ChromaticityOf(const Xyz& light) {
  const float sum = light.xyz.at(0) + light.xyz.at(1) + light.xyz.at(2);
  return {light.xyz.at(0) / sum, light.xyz.at(1) / sum};
}

// ToXyz takes each primary and the white to the chromaticity that ACEScg
// defines for it: (1, 0, 0) to red's, and so on, and (1, 1, 1) to the
// white's.
TEST(ColorimetryTest, TakesEachPrimaryAndTheWhiteToItsChromaticity) {
  const std::array<Color, 4> colors = {{
      {.rgb = {1.0F, 0.0F, 0.0F}},
      {.rgb = {0.0F, 1.0F, 0.0F}},
      {.rgb = {0.0F, 0.0F, 1.0F}},
      {.rgb = {1.0F, 1.0F, 1.0F}},
  }};
  for (std::size_t index = 0; index < colors.size(); ++index) {
    const std::array<float, 2> chromaticity =
        ChromaticityOf(ToXyz(colors.at(index)));
    EXPECT_NEAR(chromaticity.at(0), kAcescgChromaticities.at(2 * index),
                kRounding)
        << index;
    EXPECT_NEAR(chromaticity.at(1), kAcescgChromaticities.at((2 * index) + 1),
                kRounding)
        << index;
  }
}

// ToXyz takes ACEScg's white, (1, 1, 1), to kAcescgWhite, whose luminance
// Y is 1.
TEST(ColorimetryTest, GivesWhiteALuminanceOfOne) {
  const Xyz white = ToXyz({.rgb = {1.0F, 1.0F, 1.0F}});
  for (std::size_t channel = 0; channel < white.xyz.size(); ++channel) {
    EXPECT_NEAR(white.xyz.at(channel), kAcescgWhite.xyz.at(channel), kRounding);
  }
}

// ToAcescg undoes ToXyz: a color comes back as it was. One of the colors has a
// negative green: it lies outside the triangle of ACEScg's primaries.
TEST(ColorimetryTest, ComesBackToAcescg) {
  for (const Color& color : {
           Color{.rgb = {0.2F, 0.5F, 0.9F}},
           Color{.rgb = {1.0F, -0.1F, 0.05F}},
       }) {
    const Color back = ToAcescg(ToXyz(color));
    for (std::size_t channel = 0; channel < color.rgb.size(); ++channel) {
      EXPECT_NEAR(back.rgb.at(channel), color.rgb.at(channel), kRounding);
    }
  }
}

}  // namespace
}  // namespace umbra::base::colorimetry
