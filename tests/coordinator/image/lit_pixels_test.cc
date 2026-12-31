// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the figures of a color that the coordinator node measures when it
// writes a frame (include/umbra/coordinator/image/lit_pixels.h):
// - the pixels that hold light. `umbra stats` names a frame black from that
//   count, so a pixel that holds light must never be missed, and a black pixel
//   must never count, whatever its alpha;
// - the mean luminance, which `umbra stats` compares across frames. A black
//   color has 0, ACEScg's white 1, and a mix the mean of its pixels.

#include "umbra/coordinator/image/lit_pixels.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

#include "umbra/base/quantity/numbered.h"

namespace umbra::coordinator::image {
namespace {

using ::umbra::base::quantity::ChannelCount;
using ::umbra::base::quantity::PixelCount;

// Four pixels of red, green, blue and alpha. The first is black and covered,
// the second black and empty. The third has only some blue, and the fourth a
// negative red, a color outside ACEScg's triangle. The last two hold light.
TEST(LitPixelsTest, CountsThePixelsWithARedGreenOrBlueThatIsNot0) {
  const std::vector<float> color = {
      0.0F,  0.0F, 0.0F,   1.0F,  //
      0.0F,  0.0F, 0.0F,   0.0F,  //
      0.0F,  0.0F, 0.001F, 1.0F,  //
      -0.1F, 0.0F, 0.0F,   0.5F,
  };
  EXPECT_EQ(MeasureColor(color, ChannelCount(4)).lit, PixelCount(2));
}

// A color of three channels has no alpha. Its pixels are counted the same way.
TEST(LitPixelsTest, CountsAColorWithNoAlpha) {
  const std::vector<float> color = {
      0.0F, 0.0F, 0.0F,  //
      0.5F, 0.5F, 0.5F,  //
      0.0F, 0.2F, 0.0F,
  };
  EXPECT_EQ(MeasureColor(color, ChannelCount(3)).lit, PixelCount(2));
}

// A color in which every pixel is black counts none, which is what makes a
// frame black, and its mean luminance is 0.
TEST(LitPixelsTest, ABlackColorCountsNoneAndHasNoLuminance) {
  const std::vector<float> color(4 * 16, 0.0F);
  const ColorFigures figures = MeasureColor(color, ChannelCount(4));
  EXPECT_EQ(figures.lit, PixelCount(0));
  EXPECT_EQ(figures.mean_luminance, 0.0);
}

// ACEScg's white, a red, green and blue of 1, has a luminance of 1, and so has
// a color of nothing but that white, whatever its alpha.
TEST(LitPixelsTest, AColorOfWhiteHasAMeanLuminanceOf1) {
  std::vector<float> color;
  for (std::size_t pixel = 0; pixel < 16; ++pixel) {
    color.insert(color.end(), {1.0F, 1.0F, 1.0F, 0.5F});
  }
  EXPECT_NEAR(MeasureColor(color, ChannelCount(4)).mean_luminance, 1.0, 1e-6);
}

// The luminance weighs green the most and blue the least: a green of 1 is
// 0.674 bright. The mean is over every pixel, the black one too: a white, a
// green and a black average (1 + 0.674 + 0) / 3.
TEST(LitPixelsTest, TheMeanLuminanceAveragesEveryPixel) {
  const std::vector<float> color = {
      1.0F, 1.0F, 1.0F,  //
      0.0F, 1.0F, 0.0F,  //
      0.0F, 0.0F, 0.0F,
  };
  EXPECT_NEAR(MeasureColor(color, ChannelCount(3)).mean_luminance,
              (1.0 + 0.6740817658) / 3.0, 1e-6);
}

// A color of no pixel has no luminance to average, and gives 0.
TEST(LitPixelsTest, AColorOfNoPixelHasAMeanLuminanceOf0) {
  const ColorFigures figures = MeasureColor({}, ChannelCount(4));
  EXPECT_EQ(figures.lit, PixelCount(0));
  EXPECT_EQ(figures.mean_luminance, 0.0);
}

}  // namespace
}  // namespace umbra::coordinator::image
