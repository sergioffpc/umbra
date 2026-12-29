// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a pixel adds up over a batch (see
// include/umbra/render/backend/integrator/pixel_sums.h). The value of a pixel
// is right when it is the mean of the samples that the pixel kept. A sample
// with a value that is not finite is dropped whole: it leaves every value of
// the pixel, and its count, as they were. The infinite distance of a ray that
// meets nothing is not a fault, and is kept.
//
// Each test chooses its samples by hand, so the mean is known exactly.

#include "umbra/render/backend/integrator/pixel_sums.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>

#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/pixel/accumulation.h"

namespace umbra::render::backend::integrator {
namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr float kInfinity = std::numeric_limits<float>::infinity();

// A sample that meets a surface 2 m away, of normal +Z and base color
// (0.1, 0.2, 0.3), where the guiding field expects light from +X, and sees a
// light of (1, 2, 3).
PathSample Hit() {
  return {
      .seen = {.xyz = {1.0F, 2.0F, 3.0F}},
      .first =
          {
              .distance = base::quantity::Meters<float>(2.0F),
              .normal =
                  base::math::Vectorf<base::math::World>(0.0F, 0.0F, 1.0F),
              .base_color = {0.1F, 0.2F, 0.3F},
              .guiding =
                  base::math::Vectorf<base::math::World>(1.0F, 0.0F, 0.0F),
          },
  };
}

// A sample whose ray meets nothing, and sees a light of (4, 4, 4).
PathSample Miss() { return {.seen = {.xyz = {4.0F, 4.0F, 4.0F}}, .first = {}}; }

// The pixel's value is the mean of its samples. A hit and a miss give the
// mean of their light, half the hit's normal, base color and guiding
// direction, and an infinite distance, since one ray met nothing.
TEST(PixelSumsTest, IsTheMeanOfItsSamples) {
  PixelSums sums;
  sums.Add(Hit());
  sums.Add(Miss());
  const pixel::PixelValue mean = sums.Mean();
  EXPECT_EQ(sums.samples(), base::quantity::SampleCount(2));
  EXPECT_EQ(sums.dropped(), base::quantity::SampleCount(0));
  EXPECT_EQ(mean.color.xyz, (std::array{2.5F, 3.0F, 3.5F}));
  EXPECT_EQ(mean.alpha, 1.0F);
  EXPECT_EQ(mean.albedo.rgb, (std::array{0.05F, 0.1F, 0.15F}));
  EXPECT_EQ(mean.normal,
            base::math::Vectorf<base::math::World>(0.0F, 0.0F, 0.5F));
  EXPECT_EQ(mean.guiding,
            base::math::Vectorf<base::math::World>(0.5F, 0.0F, 0.0F));
  EXPECT_EQ(mean.depth, kNoHitDistance);
}

// A sample with a NaN in one channel is dropped whole. Every value of the
// pixel, and its count, are those of the samples it kept.
TEST(PixelSumsTest, DropsASampleWithANaNInAnyChannel) {
  PathSample in_light = Hit();
  in_light.seen.xyz[1] = kNaN;
  PathSample in_normal = Hit();
  in_normal.first.normal =
      base::math::Vectorf<base::math::World>(kNaN, 0.0F, 1.0F);
  PathSample in_albedo = Hit();
  in_albedo.first.base_color.rgb[2] = kNaN;
  PathSample in_depth = Hit();
  in_depth.first.distance = base::quantity::Meters<float>(kNaN);
  PathSample in_guiding = Hit();
  in_guiding.first.guiding =
      base::math::Vectorf<base::math::World>(0.0F, kNaN, 0.0F);
  PixelSums kept;
  kept.Add(Hit());
  PixelSums sums;
  sums.Add(Hit());
  for (const PathSample& sample :
       {in_light, in_normal, in_albedo, in_depth, in_guiding}) {
    sums.Add(sample);
  }
  EXPECT_EQ(sums.samples(), base::quantity::SampleCount(1));
  EXPECT_EQ(sums.dropped(), base::quantity::SampleCount(5));
  const pixel::PixelValue mean = sums.Mean();
  const pixel::PixelValue expected = kept.Mean();
  EXPECT_EQ(mean.color.xyz, expected.color.xyz);
  EXPECT_EQ(mean.albedo.rgb, expected.albedo.rgb);
  EXPECT_EQ(mean.normal, expected.normal);
  EXPECT_EQ(mean.guiding, expected.guiding);
  EXPECT_EQ(mean.depth, expected.depth);
}

// An infinity of either sign is dropped as a NaN is, in every channel but
// the distance. A distance of +∞ is that of a ray that meets nothing, and
// is kept. A distance of −∞ is dropped.
TEST(PixelSumsTest, DropsInfinitiesButTheDistanceOfAMiss) {
  PathSample bright = Hit();
  bright.seen.xyz[0] = kInfinity;
  PathSample dark = Hit();
  dark.seen.xyz[0] = -kInfinity;
  PathSample behind = Hit();
  behind.first.distance = base::quantity::Meters<float>(-kInfinity);
  PathSample beyond = Hit();
  beyond.first.distance = base::quantity::Meters<float>(kInfinity);
  PixelSums sums;
  sums.Add(bright);
  sums.Add(dark);
  sums.Add(behind);
  sums.Add(beyond);
  EXPECT_EQ(sums.samples(), base::quantity::SampleCount(1));
  EXPECT_EQ(sums.dropped(), base::quantity::SampleCount(3));
  EXPECT_EQ(sums.Mean().color.xyz, Hit().seen.xyz);
  EXPECT_EQ(sums.Mean().depth, kNoHitDistance);
}

// A pixel that kept no sample has zeros and an alpha of 1. Its count is 0,
// and the film's running mean takes nothing from it.
TEST(PixelSumsTest, IsZeroWithoutASampleKept) {
  PathSample broken = Hit();
  broken.seen.xyz[0] = kNaN;
  PixelSums sums;
  sums.Add(broken);
  const pixel::PixelValue mean = sums.Mean();
  EXPECT_EQ(sums.samples(), base::quantity::SampleCount(0));
  EXPECT_EQ(mean.color.xyz, (std::array{0.0F, 0.0F, 0.0F}));
  EXPECT_EQ(mean.depth, base::quantity::Meters<float>(0.0F));
}

}  // namespace
}  // namespace umbra::render::backend::integrator
