// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that the pixels of a color that hold light are counted
// (include/umbra/coordinator/image/lit_pixels.h). `umbra stats` names a frame
// black from that count, so a pixel that holds light must never be missed, and
// a black pixel must never count, whatever its alpha.

#include "umbra/coordinator/image/lit_pixels.h"

#include <gtest/gtest.h>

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
  EXPECT_EQ(CountLitPixels(color, ChannelCount(4)), PixelCount(2));
}

// A color of three channels has no alpha. Its pixels are counted the same way.
TEST(LitPixelsTest, CountsAColorWithNoAlpha) {
  const std::vector<float> color = {
      0.0F, 0.0F, 0.0F,  //
      0.5F, 0.5F, 0.5F,  //
      0.0F, 0.2F, 0.0F,
  };
  EXPECT_EQ(CountLitPixels(color, ChannelCount(3)), PixelCount(2));
}

// A color in which every pixel is black counts none, which is what makes a
// frame black.
TEST(LitPixelsTest, ABlackColorCountsNone) {
  const std::vector<float> color(4 * 16, 0.0F);
  EXPECT_EQ(CountLitPixels(color, ChannelCount(4)), PixelCount(0));
}

}  // namespace
}  // namespace umbra::coordinator::image
