// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the pixel filter (see include/umbra/device/pixel_filter.h): the
// sampling of offsets from its density.
//
// Filter importance sampling gives each sample a weight of 1 only if the
// offsets are distributed exactly with the filter's normalized density. So
// the tests check that sampling inverts its cumulative distribution: the
// density's integral up to the offset drawn from u, by a midpoint rule over
// the density the tests compute themselves from the Blackman-Harris window,
// is u. That shows the offsets follow the density.

#include "umbra/device/pixel_filter.h"

#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

namespace umbra::device {
namespace {

// The density of the filter's distribution along one axis, per pixel, at
// `offset` pixels from the center, w(x/W + 1/2) / (a₀ W) within the width
// and 0 beyond, from the four-term Blackman-Harris window's coefficients
// (Harris 1978), apart from the header's.
double Density(double offset) {
  constexpr double kA0 = 0.35875;
  constexpr double kA1 = 0.48829;
  constexpr double kA2 = 0.14128;
  constexpr double kA3 = 0.01168;
  constexpr double kWidth = 1.5;
  if (std::fabs(offset) > 0.5 * kWidth) {
    return 0.0;
  }
  const double phase = 2.0 * std::numbers::pi * ((offset / kWidth) + 0.5);
  const double window = kA0 - (kA1 * std::cos(phase)) +
                        (kA2 * std::cos(2.0 * phase)) -
                        (kA3 * std::cos(3.0 * phase));
  return window / (kA0 * kWidth);
}

// The integral of the filter's density from -0.75 to `offset`, by the
// midpoint rule.
double Integral(float offset) {
  constexpr int kSteps = 100000;
  const double low = -0.5 * static_cast<double>(kPixelFilterWidth);
  const double step = (static_cast<double>(offset) - low) / kSteps;
  double sum = 0.0;
  for (int index = 0; index < kSteps; ++index) {
    sum += Density(low + ((index + 0.5) * step));
  }
  return sum * step;
}

// The width that bounds a camera sample's offset to ±0.75 pixels.
TEST(PixelFilterTest, IsOnePointFiveWide) {
  EXPECT_FLOAT_EQ(kPixelFilterWidth, 1.5F);
}

// The density the tests integrate is one: its integral over the width is 1.
TEST(PixelFilterTest, DensityIntegratesToOne) {
  EXPECT_NEAR(Integral(0.75F), 1.0, 1e-6);
}

// Even at the ends of [0, 1], where the density is near 0 and a Newton
// step would overshoot, the offset stays within ±W/2.
TEST(SamplePixelFilterTest, KeepsToItsWidth) {
  for (const float uniform : {0.0F, 1e-7F, 0.5F, 0.9999999F, 1.0F}) {
    const float offset = SamplePixelFilter(uniform);
    EXPECT_GE(offset, -0.75F) << uniform;
    EXPECT_LE(offset, 0.75F) << uniform;
  }
}

// The filter is symmetric, so its median is the pixel's center.
TEST(SamplePixelFilterTest, MapsTheMiddleToTheCenter) {
  EXPECT_NEAR(SamplePixelFilter(0.5F), 0.0F, 1e-6F);
}

TEST(SamplePixelFilterTest, FollowsTheDensity) {
  // A sample at u has a fraction u of the density below it.
  for (const float uniform : {0.01F, 0.1F, 0.25F, 0.4F, 0.6F, 0.75F, 0.99F}) {
    EXPECT_NEAR(Integral(SamplePixelFilter(uniform)),
                static_cast<double>(uniform), 1e-5)
        << uniform;
  }
}

TEST(SamplePixelFilterTest, SamplesEachAxisApart) {
  const Imath::V2f offset = SamplePixelFilter(0.25F, 0.75F);

  EXPECT_FLOAT_EQ(offset.x, SamplePixelFilter(0.25F));
  EXPECT_FLOAT_EQ(offset.y, SamplePixelFilter(0.75F));
}

// Near 1, where the window is flat and C rounds to ulps of 1, as coarse as
// the uniforms themselves, every float up to 1 still lands in order, to
// well within a ten-thousandth of a pixel: the upper half is solved as the
// mirror of the lower, where C is resolved finely.
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderNearOne) {
  float previous = SamplePixelFilter(0.999F);
  for (float uniform = std::nextafter(0.999F, 1.0F); uniform < 1.0F;
       uniform = std::nextafter(uniform, 1.0F)) {
    const float offset = SamplePixelFilter(uniform);
    ASSERT_LE(previous, offset + 5e-5F) << uniform;
    previous = offset;
  }
}

}  // namespace
}  // namespace umbra::device
