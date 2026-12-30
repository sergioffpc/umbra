// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the small image, the passes and the light samples of a learning
// phase (include/umbra/contract/pass/learning.h).

#include "umbra/contract/pass/learning.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::pass {
namespace {

using ::umbra::base::math::Point2i;
using ::umbra::base::math::Raster;

// A sample that keeps every rule: light from straight up, 2 m away.
LightSample Good() {
  return {
      .position = base::math::Pointf<base::math::World>(1.0F, 2.0F, 3.0F),
      .direction = base::math::Vectorf<base::math::World>(0.0F, 1.0F, 0.0F),
      .light = 0.5F,
      .density = 0.25F,
      .distance = base::quantity::Meters<float>(2.0F),
  };
}

// The small image of 3840 × 2160 is 960 × 540. A data window that
// overscans by 2 pixels on the left and stops 5 short of the right covers
// the small pixels that hold its pixels: from -1 up to 959.
TEST(LearningImageTest, TakesOnePixelInSixteen) {
  product::Image image;
  image.resolution = {3840, 2160};
  image.window = {.first = Point2i<Raster>(-2, 0),
                  .end = Point2i<Raster>(3835, 2160)};
  image.scene_window = image.window;
  image.pixel_aspect_ratio = 2.0F;
  const product::Image small = LearningImage(image);
  EXPECT_EQ(small.resolution, (std::array<std::int32_t, 2>{960, 540}));
  EXPECT_EQ(small.window.first, Point2i<Raster>(-1, 0));
  EXPECT_EQ(small.window.end, Point2i<Raster>(959, 540));
  EXPECT_EQ(small.pixel_aspect_ratio, 2.0F);
}

// An image too small to divide keeps one pixel at least: 3 × 1 gives 1 × 1.
TEST(LearningImageTest, KeepsAPixelOfATinyImage) {
  product::Image image;
  image.resolution = {3, 1};
  image.window = {.first = Point2i<Raster>(0, 0), .end = Point2i<Raster>(3, 1)};
  image.scene_window = image.window;
  const product::Image small = LearningImage(image);
  EXPECT_EQ(small.resolution, (std::array<std::int32_t, 2>{1, 1}));
  EXPECT_EQ(small.window.width(), 1);
  EXPECT_EQ(small.window.height(), 1);
}

// The small image of a cropped image is that of the data window that the
// scene gives, so a crop learns the field of the full render. The crop of
// 16 × 16 pixels alone would give one small pixel.
TEST(LearningImageTest, TracesTheScenesWindowAndNotTheCrop) {
  product::Image image;
  image.resolution = {256, 128};
  image.window = {.first = Point2i<Raster>(32, 16),
                  .end = Point2i<Raster>(48, 32)};
  image.scene_window = {.first = Point2i<Raster>(0, 0),
                        .end = Point2i<Raster>(256, 128)};
  const product::Image small = LearningImage(image);
  EXPECT_EQ(small.window.first, Point2i<Raster>(0, 0));
  EXPECT_EQ(small.window.end, Point2i<Raster>(64, 32));
  EXPECT_EQ(small.scene_window, small.window);
}

// The passes of round 0 are 2^24 to 2^24 + 3, and those of round 1 follow.
TEST(LearningPassTest, RoundsTakePassesBeyondAnyImage) {
  EXPECT_EQ(LearningPass(RoundIndex(0), base::quantity::PassIndex(0)),
            base::quantity::PassIndex(1U << 24U));
  EXPECT_EQ(LearningPass(RoundIndex(1), base::quantity::PassIndex(2)),
            base::quantity::PassIndex((1U << 24U) + 6U));
}

// A sample keeps the rules of LightSample. Light from infinitely far is
// one, and each broken rule is not.
TEST(IsLightSampleTest, RefusesEachBrokenRule) {
  EXPECT_TRUE(IsLightSample(Good()));
  LightSample far = Good();
  far.distance =
      base::quantity::Meters<float>(std::numeric_limits<float>::infinity());
  EXPECT_TRUE(IsLightSample(far));
  LightSample dark = Good();
  dark.light = 0.0F;
  EXPECT_TRUE(IsLightSample(dark));

  LightSample negative = Good();
  negative.light = -1.0F;
  EXPECT_FALSE(IsLightSample(negative));
  LightSample no_density = Good();
  no_density.density = 0.0F;
  EXPECT_FALSE(IsLightSample(no_density));
  LightSample long_direction = Good();
  long_direction.direction =
      base::math::Vectorf<base::math::World>(0.0F, 2.0F, 0.0F);
  EXPECT_FALSE(IsLightSample(long_direction));
  LightSample here = Good();
  here.distance = base::quantity::Meters<float>(0.0F);
  EXPECT_FALSE(IsLightSample(here));
  LightSample nowhere = Good();
  nowhere.position = base::math::Pointf<base::math::World>(
      std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F);
  EXPECT_FALSE(IsLightSample(nowhere));
}

}  // namespace
}  // namespace umbra::contract::pass
