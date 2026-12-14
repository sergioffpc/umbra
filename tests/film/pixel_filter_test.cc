// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the pixel filter (see include/umbra/film/pixel_filter.h): the
// sampling of offsets from its density.
//
// Filter importance sampling gives each sample a weight of 1 only if the
// offsets are distributed exactly with the filter's normalized density. So
// the tests check that sampling inverts its cumulative distribution: the
// density's integral up to the offset drawn from u, by a midpoint rule over
// the density the tests compute themselves from the Blackman-Harris window,
// is u. That shows the offsets follow the density. And they check that C
// itself keeps its relative precision near 0, where its closed form
// cancels: the inversion is in order only where C is, since a root moves
// with C's rounding divided by the window there, close to 0.
//
// And, as property tests over every uniform of tests/math/property_domains.h,
// 0 and the largest float below 1 among them, the three properties that
// make SamplePixelFilter the inverse of a cumulative distribution: it stays
// within the filter's width, where the density lives; it is monotonic, to
// within kMonotonicTolerance, since a cumulative distribution increases,
// so that a larger uniform never lands to the left of a smaller one; and
// its cumulative at the offset it gives is the uniform it was given.
// Inversion draws from the density only if all three hold for every
// uniform, not only for those a hand picks.
//
// And, as the integrator's tests check every sampling routine, by the
// chi-square test of tests/integrator/chi_square.h: the offsets of both axes
// together, drawn from a million pairs of uniforms, fill a histogram over
// the filter's square as its density f(x, y) = p(x) p(y) predicts. That
// checks the two axes as the camera takes them, the separable product
// included, and every uniform's offset at once rather than one by one.

#include "umbra/film/pixel_filter.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>

#include "chi_square.h"
#include "property_domains.h"
#include "umbra/math/plane.h"
#include "umbra/math/spaces.h"

namespace umbra::film {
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
  const math::Vector2f<math::Raster> offset = SamplePixelFilter({0.25F, 0.75F});

  EXPECT_FLOAT_EQ(offset.x(), SamplePixelFilter(0.25F));
  EXPECT_FLOAT_EQ(offset.y(), SamplePixelFilter(0.75F));
}

// The offsets of a million pairs of uniforms, in a histogram of 30 × 30
// cells of a twentieth of a pixel, follow the filter's density, the product
// of each axis's: the samples a pixel takes are distributed with its
// filter, which makes the weight of each 1.
TEST(SamplePixelFilterTest, PassesTheChiSquareTest) {
  constexpr double kHalfWidth = 0.5 * static_cast<double>(kPixelFilterWidth);
  const auto sampler = [](const math::Point2f<math::UnitSquare>& uniforms) {
    const math::Vector2f<math::Raster> offset = SamplePixelFilter(uniforms);
    return integrator::testing::ChartPoint(static_cast<double>(offset.x()),
                                           static_cast<double>(offset.y()));
  };
  const auto density = [](const integrator::testing::ChartPoint& offset) {
    return Density(offset.x()) * Density(offset.y());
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

// How far, in pixels, a larger uniform's offset may fall to the left of a
// smaller one's: four ulps of an offset near the filter's edge, 2⁻²⁴ each,
// twice the largest crossing measured over every float of [0, 1/2], with
// and without FMA contraction, which is 1.2·10⁻⁷ pixels. Where C is close
// to 0 it is computed without cancellation (Cumulative's series), so its
// relative rounding is a few ulps of C, and a root moves by a fraction of
// a float's resolution in s; the rest is the rounding of x = W (s − 1/2).
constexpr float kMonotonicTolerance = 2.4e-7F;

// The largest offset by which the floats from `from` on, 2¹⁶ of them, each
// fall to the left of the one before.
float LargestCrossing(float from) {
  constexpr int kCount = 1 << 16;
  float uniform = from;
  float previous = SamplePixelFilter(uniform);
  float largest = 0.0F;
  for (int index = 0; index < kCount; ++index) {
    uniform = std::nextafter(uniform, 1.0F);
    const float offset = SamplePixelFilter(uniform);
    largest = std::max(largest, previous - offset);
    previous = offset;
  }
  return largest;
}

// Near 1, where the window is flat and C rounds to ulps of 1, as coarse as
// the uniforms themselves, every float up to 1 still lands in order: the
// upper half is solved as the mirror of the lower, where C is resolved
// finely.
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderNearOne) {
  float previous = SamplePixelFilter(0.999F);
  for (float uniform = std::nextafter(0.999F, 1.0F); uniform < 1.0F;
       uniform = std::nextafter(uniform, 1.0F)) {
    const float offset = SamplePixelFilter(uniform);
    ASSERT_LE(previous, offset + kMonotonicTolerance) << uniform;
    previous = offset;
  }
}

// Near 0, where C grows only as the window does, from w(0) ≈ 6·10⁻⁵, its
// closed form cancels to a value thousands of times smaller than its terms,
// and neighboring uniforms crossed by up to 1.5·10⁻⁵ pixels, around
// u ≈ 2.6·10⁻⁶. And from u ≈ 1.13·10⁻⁴, a Newton step that had converged
// but rounded onto the bracket's end gave way to bisection, which stopped
// some 10⁻⁶ off the root. Neither leaves neighbors out of order now.
TEST(SamplePixelFilterTest, KeepsNeighborsInOrderNearZero) {
  for (const float from : {0.0F, 2.5e-6F, 1.129e-4F}) {
    EXPECT_LE(LargestCrossing(from), kMonotonicTolerance) << from;
  }
}

// A reference C(s), in double, from the closed form, with the header's
// float coefficients: in double, its cancellation near s = 0 costs about
// 10⁻¹² of C, far under float's rounding. The coefficients are the
// header's so that the reference is the same function, w(0) included,
// which the four coefficients cancel to and which their decimal values
// would move by 10⁻⁴ of itself.
double ReferenceCumulative(double across) {
  const auto a_0 = static_cast<double>(pixel_filter_internal::kA0);
  const auto a_1 = static_cast<double>(pixel_filter_internal::kA1);
  const auto a_2 = static_cast<double>(pixel_filter_internal::kA2);
  const auto a_3 = static_cast<double>(pixel_filter_internal::kA3);
  const double phase = 2.0 * std::numbers::pi * across;
  return ((a_0 * across) - (a_1 * std::sin(phase) / (2.0 * std::numbers::pi)) +
          (a_2 * std::sin(2.0 * phase) / (4.0 * std::numbers::pi)) -
          (a_3 * std::sin(3.0 * phase) / (6.0 * std::numbers::pi))) /
         a_0;
}

// C keeps its relative precision down to s = 0, through the handover from
// its series to its closed form at s = 1/4: within 2·10⁻⁶ of itself, where
// the closed form alone strays by 10⁻³ near s = 0.
TEST(PixelFilterCumulativeTest, KeepsItsRelativePrecisionNearZero) {
  constexpr double kRelativeTolerance = 2e-6;
  const auto check = [](float across) {
    const double reference = ReferenceCumulative(static_cast<double>(across));
    EXPECT_NEAR(pixel_filter_internal::Cumulative(across), reference,
                kRelativeTolerance * reference)
        << across;
  };
  for (float across = 1e-6F; across <= 0.5F; across *= 1.01F) {
    check(across);
  }
  float across = 0.25F;
  for (int index = 0; index < 1024; ++index) {
    across = std::nextafter(across, 0.0F);
  }
  for (int index = 0; index < 2048; ++index) {
    check(across);
    across = std::nextafter(across, 1.0F);
  }
}

// How far, in u, the density's integral up to a sampled offset may lie
// from the uniform: the solver stops once a step moves s by less than
// 10⁻⁷, which moves C by at most 10⁻⁷ / a₀ ≈ 2.8·10⁻⁷ since C' = w / a₀ ≤
// 1 / a₀, and C's float arithmetic rounds by a few ulps of 1, about 6·10⁻⁸
// each. The integral is the tests' own (Integral), not the header's C, so
// that the property does not check the header against itself.
constexpr double kInversionTolerance = 1e-6;

// The property: the offset of `uniform` lies within the filter's width.
void StaysWithinTheWidth(float uniform) {
  const float offset = SamplePixelFilter(uniform);
  EXPECT_GE(offset, -0.5F * kPixelFilterWidth);
  EXPECT_LE(offset, 0.5F * kPixelFilterWidth);
}
FUZZ_TEST(SamplePixelFilterTest, StaysWithinTheWidth)
    .WithDomains(math::testing::Uniforms());

// The property: the larger of `first` and `second` never lands to the left
// of the smaller by more than kMonotonicTolerance, nor does the float just
// above `first`, the closest pair two draws would rarely give.
void IsMonotonic(float first, float second) {
  EXPECT_LE(SamplePixelFilter(std::min(first, second)),
            SamplePixelFilter(std::max(first, second)) + kMonotonicTolerance);
  const float next = std::nextafter(first, 1.0F);
  if (next < 1.0F) {
    EXPECT_LE(SamplePixelFilter(first),
              SamplePixelFilter(next) + kMonotonicTolerance)
        << next;
  }
}
FUZZ_TEST(SamplePixelFilterTest, IsMonotonic)
    .WithDomains(math::testing::Uniforms(), math::testing::Uniforms());

// The property: the cumulative at the offset of `uniform`, s = x / W + 1/2,
// is `uniform`.
void InvertsTheCumulative(float uniform) {
  EXPECT_NEAR(Integral(SamplePixelFilter(uniform)),
              static_cast<double>(uniform), kInversionTolerance);
}
FUZZ_TEST(SamplePixelFilterTest, InvertsTheCumulative)
    .WithDomains(math::testing::Uniforms());

}  // namespace
}  // namespace umbra::film
