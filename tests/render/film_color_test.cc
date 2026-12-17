// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a film's planes become what their vars show
// (include/umbra/render/film_color.h).

#include "umbra/render/film_color.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"

namespace umbra::render {
namespace {

// A pixel of light shows the ACEScg color whose XYZ it holds, and keeps its
// alpha. Three pixels show it: ACEScg's white, an ordinary color, and a
// color outside the ACEScg triangle, whose red channel is negative.
TEST(FilmColorTest, ShowsTheAcescgOfItsXyzAndKeepsTheAlpha) {
  // ACEScg's white, an ordinary color, and a color outside the ACEScg
  // triangle.
  constexpr std::array<std::array<float, 4>, 3> kPixels = {
      {
          {1.0F, 1.0F, 1.0F, 1.0F},
          {0.8F, 0.2F, 0.1F, 0.25F},
          {-0.1F, 0.6F, 0.3F, 0.0F},
      },
  };
  std::vector<float> plane;
  for (const auto& [red, green, blue, alpha] : kPixels) {
    const device::Xyz light = device::ToXyz({.rgb = {red, green, blue}});
    plane.insert(plane.end(), light.xyz.begin(), light.xyz.end());
    plane.push_back(alpha);
  }
  std::vector<float> shown(plane.size());
  ShowPlane(FilmValue::kXyz, plane, shown);
  for (std::size_t pixel = 0; pixel < kPixels.size(); ++pixel) {
    for (std::size_t channel = 0; channel < 4; ++channel) {
      EXPECT_NEAR(shown.at((pixel * 4) + channel),
                  kPixels.at(pixel).at(channel), 1e-6F)
          << "pixel " << pixel << ", channel " << channel;
    }
  }
}

// A plane that holds no light is shown as it is. A plane of five floats,
// one negative, comes out unchanged.
TEST(FilmColorTest, CopiesAPlaneThatHoldsNoLight) {
  const std::vector<float> plane = {0.0F, -1.0F, 7.5F, 0.25F, 3.0F};
  std::vector<float> shown(plane.size());
  ShowPlane(FilmValue::kAsShown, plane, shown);
  EXPECT_EQ(shown, plane);
}

}  // namespace
}  // namespace umbra::render
