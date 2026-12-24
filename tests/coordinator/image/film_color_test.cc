// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that the planes of a film become the right pixels
// (include/umbra/coordinator/image/film_color.h). A plane of light has to turn
// from CIE XYZ into ACEScg, or every image would have wrong colors. A plane of
// anything else has to stay as it is, or a depth would turn into nonsense.

#include "umbra/coordinator/image/film_color.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"

namespace umbra::coordinator::image {
namespace {

// A pixel of light shows the ACEScg color whose XYZ it holds, and keeps its
// alpha. The test takes three ACEScg colors and turns each into XYZ, to make
// the plane. ShowPlane has to give the three colors back.
TEST(FilmColorTest, ShowsTheAcescgOfItsXyzAndKeepsTheAlpha) {
  // ACEScg's white, an ordinary color, and a color outside the ACEScg
  // triangle, whose red is negative.
  constexpr std::array<std::array<float, 4>, 3> kPixels = {
      {
          {1.0F, 1.0F, 1.0F, 1.0F},
          {0.8F, 0.2F, 0.1F, 0.25F},
          {-0.1F, 0.6F, 0.3F, 0.0F},
      },
  };
  std::vector<float> plane;
  for (const auto& [red, green, blue, alpha] : kPixels) {
    const base::colorimetry::Xyz light =
        base::colorimetry::ToXyz({.rgb = {red, green, blue}});
    plane.insert(plane.end(), light.xyz.begin(), light.xyz.end());
    plane.push_back(alpha);
  }
  std::vector<float> shown(plane.size());
  ShowPlane(contract::product::FilmValue::kXyz, plane, shown);
  for (std::size_t pixel = 0; pixel < kPixels.size(); ++pixel) {
    for (std::size_t channel = 0; channel < 4; ++channel) {
      EXPECT_NEAR(shown.at((pixel * 4) + channel),
                  kPixels.at(pixel).at(channel), 1e-6F)
          << "pixel " << pixel << ", channel " << channel;
    }
  }
}

// A plane that holds no light is shown as it is. A plane of five floats, one
// of them negative, comes out unchanged. Five floats are no whole number of
// pixels of light, so the test also shows that ShowPlane does not read them as
// such.
TEST(FilmColorTest, CopiesAPlaneThatHoldsNoLight) {
  const std::vector<float> plane = {0.0F, -1.0F, 7.5F, 0.25F, 3.0F};
  std::vector<float> shown(plane.size());
  ShowPlane(contract::product::FilmValue::kAsShown, plane, shown);
  EXPECT_EQ(shown, plane);
}

}  // namespace
}  // namespace umbra::coordinator::image
