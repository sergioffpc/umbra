// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of CIE XYZ and ACEScg (see
// include/umbra/base/colorimetry/colorimetry.h). The matrices are right when
// they take the white and each primary to the chromaticities that define
// ACEScg, and back.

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

// ToAcescg inverts ToXyz: a color comes back as it was. One of the colors,
// with a negative green, lies outside AP1's triangle.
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
