// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the pixel filter
// (include/umbra/render/backend/pixel/pixel_filter.h): the offsets it draws
// around a pixel's center.
//
// Every sample counts the same, with a weight of 1. That is right only if the
// samples fall exactly as thickly as the filter weighs each place. Otherwise
// the image is filtered by some other filter, and still looks plausible. So the
// tests check how the offsets fall.
//
// The main check follows from how an offset is drawn. The offset of the random
// number u has a share u of all samples to its left. The offset of 0.25 has a
// quarter of them to its left. The tests compute that share themselves. They
// cut the filter into many thin strips, and add up the strips to the left of
// the offset (Integral). The sum must be u.
//
// Property tests run over every uniform of tests/base/math/property_domains.h,
// 0 and the largest float below 1 among them. They check what makes
// SamplePixelFilter the inverse of the cumulative distribution:
//
// - The offset stays within the filter's width.
// - A larger uniform never lands to the left of a smaller one, within
//   kMonotonicTolerance. The cumulative distribution increases, so its inverse
//   does too.
// - The share to the left of the offset is the uniform that gave the offset.
// - The offset is the exact one, solved in double, within the error the
//   header states.
//
// These have to hold for every uniform, not only for a few picked by hand.
//
// One more test checks both axes together, as the camera takes them. It draws a
// million offsets, and counts how many fall in each cell of a grid. The counts
// must follow the filter's density, f(x, y) = p(x) p(y). A chi-square test says
// whether they do (tests/render/backend/integrator/chi_square.h). The
// integrator's tests check every sampling routine in the same way.

#include "umbra/render/backend/pixel/pixel_filter.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>

#include "chi_square.h"
#include "property_domains.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/uniform_number.h"

namespace umbra::render::backend::pixel {
namespace {

// The density of the filter's distribution along one axis, per pixel, at
// `offset` pixels from the center. It is w(x/W + 1/2) / (a₀ W) within the
// width, and 0 beyond. The coefficients of the four-term Blackman-Harris
// window come from Harris 1978, not from the header.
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

// The integral of the filter's density from −0.75 to `offset`: the share of the
// samples that land to the left of `offset`. The midpoint rule computes it. It
// cuts the range into strips, takes the density in the middle of each, and adds
// up the strips' areas.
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

// The cumulative distribution C(s) of the filter along one axis, in
// double, by its closed form. Here s runs from 0 to 1 across the width. The
// coefficients are Harris's, as float holds them. The header's C integrates
// those floats, and near s = 0 they cancel to w(0) ≈ 6·10⁻⁵. So their
// rounding moves C⁻¹ there by up to 5·10⁻⁴ of itself.
double ExactCumulative(double across) {
  constexpr auto kA0 = static_cast<double>(0.35875F);
  constexpr auto kA1 = static_cast<double>(0.48829F);
  constexpr auto kA2 = static_cast<double>(0.14128F);
  constexpr auto kA3 = static_cast<double>(0.01168F);
  const double phase = 2.0 * std::numbers::pi * across;
  return ((kA0 * across) - (kA1 / (2.0 * std::numbers::pi) * std::sin(phase)) +
          (kA2 / (4.0 * std::numbers::pi) * std::sin(2.0 * phase)) -
          (kA3 / (6.0 * std::numbers::pi) * std::sin(3.0 * phase))) /
         kA0;
}

// The exact offset of `uniform`, in pixels: W (C⁻¹(u) − 1/2), with C⁻¹
// solved in double by 64 bisections of [0, 1]. Each bisection halves the range
// that holds the root.
double ExactOffset(float uniform) {
  double low = 0.0;
  double high = 1.0;
  for (int step = 0; step < 64; ++step) {
    const double middle = 0.5 * (low + high);
    if (ExactCumulative(middle) < static_cast<double>(uniform)) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return (0.5 * (low + high) - 0.5) * static_cast<double>(kPixelFilterWidth);
}

// The offset that SamplePixelFilter gives the uniform number `uniform`.
float OffsetOf(float uniform) {
  return SamplePixelFilter(base::quantity::UniformNumber(uniform));
}

// The filter is 1.5 pixels wide. That width bounds a camera sample's
// offset to ±0.75 pixels.
TEST(PixelFilterTest, IsOnePointFiveWide) {
  EXPECT_FLOAT_EQ(kPixelFilterWidth, 1.5F);
}

// The tests' own density is a true density: its integral over the width
// is 1.
TEST(PixelFilterTest, DensityIntegratesToOne) {
  EXPECT_NEAR(Integral(0.75F), 1.0, 1e-6);
}

// The offset stays within ±W/2. That holds even at the ends of [0, 1),
// where the density is near 0 and a Newton step would overshoot.
TEST(SamplePixelFilterTest, KeepsToItsWidth) {
  for (const float uniform : {0.0F, 1e-7F, 0.5F, 0.9999999F,
                              base::quantity::kLargestUniformNumber.Value()}) {
    const float offset = OffsetOf(uniform);
    EXPECT_GE(offset, -0.75F) << uniform;
    EXPECT_LE(offset, 0.75F) << uniform;
  }
}

// The filter is symmetric, so its median is the pixel's center. The
// uniform 1/2 gives the offset 0.
TEST(SamplePixelFilterTest, MapsTheMiddleToTheCenter) {
  EXPECT_NEAR(OffsetOf(0.5F), 0.0F, 1e-6F);
}

// The offsets follow the density. The offset of u has a share u of the samples
// to its left, for seven uniforms across [0, 1].
TEST(SamplePixelFilterTest, FollowsTheDensity) {
  for (const float uniform : {0.01F, 0.1F, 0.25F, 0.4F, 0.6F, 0.75F, 0.99F}) {
    EXPECT_NEAR(Integral(OffsetOf(uniform)), static_cast<double>(uniform), 1e-5)
        << uniform;
  }
}

// The 2D sampler samples each axis on its own. The uniforms (0.25, 0.75)
// give the offsets that 0.25 and 0.75 give alone.
TEST(SamplePixelFilterTest, SamplesEachAxisApart) {
  const base::math::Vector2f<base::math::Raster> offset =
      SamplePixelFilter({0.25F, 0.75F});

  EXPECT_FLOAT_EQ(offset.x(), OffsetOf(0.25F));
  EXPECT_FLOAT_EQ(offset.y(), OffsetOf(0.75F));
}

// The samples of a pixel fall as thickly as its filter weighs each place, which
// makes the weight of each 1. The offsets of a million pairs of uniforms are
// counted in a grid of 30 × 30 cells, each a twentieth of a pixel wide. The
// counts follow the filter's density, the product of the two axes' densities.
TEST(SamplePixelFilterTest, PassesTheChiSquareTest) {
  constexpr double kHalfWidth = 0.5 * static_cast<double>(kPixelFilterWidth);
  const auto sampler =
      [](const base::math::Point2f<base::math::UnitSquare>& uniforms) {
        const base::math::Vector2f<base::math::Raster> offset =
            SamplePixelFilter(uniforms);
        return integrator::testing::ChartPoint(static_cast<double>(offset.x()),
                                               static_cast<double>(offset.y()));
      };
  const auto density = [](const integrator::testing::ChartPoint& offset) {
    return integrator::testing::ChartDensity(
        static_cast<float>(Density(offset.x()) * Density(offset.y())));
  };
  EXPECT_TRUE(
      integrator::testing::FollowsDensity(sampler, density,
                                          {
                                              .min = {-kHalfWidth, -kHalfWidth},
                                              .max = {kHalfWidth, kHalfWidth},
                                              .columns = 30,
                                              .rows = 30,
                                          },
                                          1000000));
}

// How far, in pixels, a larger uniform's offset may fall left of a smaller
// one's. An ulp is the gap between two neighboring floats, 2⁻²⁴ for an offset
// near the filter's edge. The tolerance is four of them. That is twice the
// largest crossing measured over every float
// of [0, 1/2], with and without FMA contraction: 1.2·10⁻⁷ pixels. The bound
// rests on C keeping its relative precision near s = 0 (Cumulative in
// include/umbra/render/backend/pixel/pixel_filter.h).
constexpr float kMonotonicTolerance = 2.4e-7F;

// The largest distance by which an offset falls left of the one before,
// over the 2¹⁶ floats from `from` on.
float LargestCrossing(float from) {
  constexpr int kCount = 1 << 16;
  float uniform = from;
  float previous = OffsetOf(uniform);
  float largest = 0.0F;
  for (int index = 0; index < kCount; ++index) {
    uniform = std::nextafter(uniform, 1.0F);
    const float offset = OffsetOf(uniform);
    largest = std::max(largest, previous - offset);
    previous = offset;
  }
  return largest;
}

// Neighboring uniforms land in order near 1. There the cumulative distribution
// C is almost flat, and rounds as coarsely as the uniforms themselves. Every
// float from 0.999 up to 1 still lands in order, because the upper half is
// solved as the mirror of the lower half, where a float is much finer.
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderNearOne) {
  float previous = OffsetOf(0.999F);
  for (float uniform = std::nextafter(0.999F, 1.0F); uniform < 1.0F;
       uniform = std::nextafter(uniform, 1.0F)) {
    const float offset = OffsetOf(uniform);
    ASSERT_LE(previous, offset + kMonotonicTolerance) << uniform;
    previous = offset;
  }
}

// Neighboring uniforms land in order near 0 too. There C is many times
// smaller than the terms of its closed form (Cumulative). The test checks
// two places:
// - around u ≈ 2.6·10⁻⁶, where the closed form alone would cross neighbors
//   the most;
// - around u ≈ 1.13·10⁻⁴, where the solver's Newton step converges onto the
//   end of its bracket (NextIterate).
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderNearZero) {
  for (const float from : {2.63e-6F, 1.129e-4F}) {
    EXPECT_LE(LargestCrossing(from), kMonotonicTolerance) << from;
  }
}

// How far, in pixels, an offset may lie from the exact one. The tolerance
// is twice the largest error measured over every float of [0, 1/2], with
// and without FMA contraction: 1.13·10⁻⁷ pixels. The header states that
// bound (SamplePixelFilter in
// include/umbra/render/backend/pixel/pixel_filter.h).
constexpr double kRootTolerance = 2.3e-7;

// The offset is the exact root within kRootTolerance, across [0, 1]. The
// test checks 2¹⁶ + 1 uniforms evenly spaced from 0 to 1. They cross every
// interval of the solver's starting table, and both of C's forms.
TEST(SamplePixelFilterTest, MatchesTheExactRoot) {
  constexpr int kCount = 1 << 16;
  for (int index = 0; index <= kCount; ++index) {
    const float uniform = std::min(static_cast<float>(index) / kCount,
                                   std::nextafter(1.0F, 0.0F));
    EXPECT_NEAR(OffsetOf(uniform), ExactOffset(uniform), kRootTolerance)
        << uniform;
  }
}

// Neighboring uniforms land in order across the nodes of the solver's
// starting table. There the start's slope changes, and so do the Newton
// steps that follow it. The test checks the 2¹⁶ floats around four nodes:
// 1/512 and 2/512, where C⁻¹ bends the most, then 1/4 and 255/512.
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderAcrossTheStartTable) {
  for (const float node :
       {1.0F / 512.0F, 2.0F / 512.0F, 0.25F, 255.0F / 512.0F}) {
    float from = node;
    for (int step = 0; step < (1 << 15); ++step) {
      from = std::nextafter(from, 0.0F);
    }
    EXPECT_LE(LargestCrossing(from), kMonotonicTolerance) << node;
  }
}

// How far, in u, the density's integral up to a sampled offset may lie
// from the uniform. The solver stops once a step moves s by less than 10⁻⁷.
// Such a step moves C by at most 10⁻⁷ / a₀ ≈ 2.8·10⁻⁷, since
// C' = w / a₀ ≤ 1 / a₀. C's float arithmetic also rounds by a few ulps of 1,
// about 6·10⁻⁸ each. The integral is the tests' own (Integral), not the
// header's C. So the property does not check the header against itself.
constexpr double kInversionTolerance = 1e-6;

// The offset of any `uniform` lies within the filter's width.
void StaysWithinTheWidth(float uniform) {
  const float offset = OffsetOf(uniform);
  EXPECT_GE(offset, -0.5F * kPixelFilterWidth);
  EXPECT_LE(offset, 0.5F * kPixelFilterWidth);
}
FUZZ_TEST(SamplePixelFilterTest, StaysWithinTheWidth)
    .WithDomains(base::math::testing::Uniforms());

// A larger uniform never lands left of a smaller one by more than
// kMonotonicTolerance. The test checks `first` against `second`. It also
// checks `first` against the float just above it. Two draws would rarely
// give that closest pair.
void IsMonotonic(float first, float second) {
  EXPECT_LE(OffsetOf(std::min(first, second)),
            OffsetOf(std::max(first, second)) + kMonotonicTolerance);
  const float next = std::nextafter(first, 1.0F);
  if (next < 1.0F) {
    EXPECT_LE(OffsetOf(first), OffsetOf(next) + kMonotonicTolerance) << next;
  }
}
FUZZ_TEST(SamplePixelFilterTest, IsMonotonic)
    .WithDomains(base::math::testing::Uniforms(),
                 base::math::testing::Uniforms());

// The cumulative distribution at the offset of any `uniform` is `uniform`.
void InvertsTheCumulative(float uniform) {
  EXPECT_NEAR(Integral(OffsetOf(uniform)), static_cast<double>(uniform),
              kInversionTolerance);
}
FUZZ_TEST(SamplePixelFilterTest, InvertsTheCumulative)
    .WithDomains(base::math::testing::Uniforms());

// The offset of any `uniform` is the exact root within kRootTolerance.
void MatchesTheExactRootEverywhere(float uniform) {
  EXPECT_NEAR(OffsetOf(uniform), ExactOffset(uniform), kRootTolerance);
}
FUZZ_TEST(SamplePixelFilterTest, MatchesTheExactRootEverywhere)
    .WithDomains(base::math::testing::Uniforms());

}  // namespace
}  // namespace umbra::render::backend::pixel
