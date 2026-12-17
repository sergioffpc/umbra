// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the sums of a pixel over a batch (see
// include/umbra/integrator/pixel_sums.h). A pixel's value is right when it
// is the mean of the samples it kept. A sample that is not finite is dropped
// whole: it leaves every value of the pixel, and its count, as they were.
// The infinite distance of a ray that meets nothing is a value, and is kept.
//
// Each test chooses its samples, so the mean is known exactly.

#include "umbra/integrator/pixel_sums.h"

#include <gtest/gtest.h>

#include <array>
#include <limits>

#include "umbra/core/quantity.h"
#include "umbra/device/colorimetry.h"
#include "umbra/film/accumulation.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::integrator {
namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr float kInfinity = std::numeric_limits<float>::infinity();

// A sample that meets a surface 2 m away, of normal +Z and base color
// (0.1, 0.2, 0.3), and sees a light of (1, 2, 3).
PathSample Hit() {
  return {
      .seen = {.xyz = {1.0F, 2.0F, 3.0F}},
      .first =
          {
              .distance = core::Meters<float>(2.0F),
              .normal = math::Vectorf<math::World>(0.0F, 0.0F, 1.0F),
              .base_color = {0.1F, 0.2F, 0.3F},
          },
  };
}

// A sample whose ray meets nothing, and sees a light of (4, 4, 4).
PathSample Miss() { return {.seen = {.xyz = {4.0F, 4.0F, 4.0F}}, .first = {}}; }

// The pixel's value is the mean of its samples. A hit and a miss give the
// mean of their light, half the hit's normal and base color, and an
// infinite distance, since one ray met nothing.
TEST(PixelSumsTest, IsTheMeanOfItsSamples) {
  PixelSums sums;
  EXPECT_EQ(sums.Add(Hit()), SampleFate::kKept);
  EXPECT_EQ(sums.Add(Miss()), SampleFate::kKept);
  const film::PixelValue mean = sums.Mean();
  EXPECT_EQ(sums.samples(), 2U);
  EXPECT_EQ(sums.dropped(), 0U);
  EXPECT_EQ(mean.color.xyz, (std::array{2.5F, 3.0F, 3.5F}));
  EXPECT_EQ(mean.alpha, 1.0F);
  EXPECT_EQ(mean.albedo, (std::array{0.05F, 0.1F, 0.15F}));
  EXPECT_EQ(mean.normal, (std::array{0.0F, 0.0F, 0.5F}));
  EXPECT_EQ(mean.depth, kNoHitDistance);
}

// A sample with a NaN in one channel is dropped whole. Every value of the
// pixel, and its count, are those of the samples it kept.
TEST(PixelSumsTest, DropsASampleWithANaNInAnyChannel) {
  PathSample in_light = Hit();
  in_light.seen.xyz[1] = kNaN;
  PathSample in_normal = Hit();
  in_normal.first.normal = math::Vectorf<math::World>(kNaN, 0.0F, 1.0F);
  PathSample in_albedo = Hit();
  in_albedo.first.base_color[2] = kNaN;
  PathSample in_depth = Hit();
  in_depth.first.distance = core::Meters<float>(kNaN);
  PixelSums kept;
  kept.Add(Hit());
  PixelSums sums;
  sums.Add(Hit());
  for (const PathSample& sample : {in_light, in_normal, in_albedo, in_depth}) {
    EXPECT_EQ(sums.Add(sample), SampleFate::kDropped);
  }
  EXPECT_EQ(sums.samples(), 1U);
  EXPECT_EQ(sums.dropped(), 4U);
  const film::PixelValue mean = sums.Mean();
  const film::PixelValue expected = kept.Mean();
  EXPECT_EQ(mean.color.xyz, expected.color.xyz);
  EXPECT_EQ(mean.albedo, expected.albedo);
  EXPECT_EQ(mean.normal, expected.normal);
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
  behind.first.distance = core::Meters<float>(-kInfinity);
  PathSample beyond = Hit();
  beyond.first.distance = core::Meters<float>(kInfinity);
  PixelSums sums;
  EXPECT_EQ(sums.Add(bright), SampleFate::kDropped);
  EXPECT_EQ(sums.Add(dark), SampleFate::kDropped);
  EXPECT_EQ(sums.Add(behind), SampleFate::kDropped);
  EXPECT_EQ(sums.Add(beyond), SampleFate::kKept);
  EXPECT_EQ(sums.samples(), 1U);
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
  const film::PixelValue mean = sums.Mean();
  EXPECT_EQ(sums.samples(), 0U);
  EXPECT_EQ(mean.color.xyz, (std::array{0.0F, 0.0F, 0.0F}));
  EXPECT_EQ(mean.depth, core::Meters<float>(0.0F));
}

}  // namespace
}  // namespace umbra::integrator
