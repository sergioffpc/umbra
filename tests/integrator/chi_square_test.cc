// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the chi-square test itself (see chi_square.h), which judges
// every sampling routine: a judge that passes everything, or nothing, would
// make those tests worthless. So it is checked on routines whose answer is
// known: it passes routines that draw from their density, fails one that
// draws from another density, and fails samples outside the density's
// support. Its p-values are checked against the tables of the chi-square
// distribution, an independent source, and against the closed forms of its
// tail for one and two degrees of freedom.

#include "chi_square.h"

#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

namespace umbra::integrator::testing {
namespace {

// The unit square, cut into 20 × 20 cells.
constexpr SampledRectangle kUnitSquare{
    .min = Imath::V2d(0.0),
    .max = Imath::V2d(1.0),
    .columns = 20,
    .rows = 20,
};

// The uniform density over the unit square: 1 per unit area.
double Uniform(const Imath::V2d& /*point*/) { return 1.0; }

// For two degrees of freedom, the tail is e^(−x/2).
TEST(ChiSquareTailTest, IsExponentialForTwoDegrees) {
  for (const double statistic : {0.5, 2.0, 4.0, 10.0, 40.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 2.0), std::exp(-0.5 * statistic),
                1e-12)
        << statistic;
  }
}

// For one degree of freedom, χ² is the square of a standard normal
// variable, and its tail is erfc(√(x/2)).
TEST(ChiSquareTailTest, IsTheNormalTailForOneDegree) {
  for (const double statistic : {0.1, 1.0, 3.0, 9.0, 25.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 1.0),
                std::erfc(std::sqrt(0.5 * statistic)), 1e-12)
        << statistic;
  }
}

// The critical values of the tables (NIST/SEMATECH e-Handbook of
// Statistical Methods, §1.3.6.7.4): each has a tail of 0.05 or 0.01, on
// either side of the switch from the series to the continued fraction.
TEST(ChiSquareTailTest, MatchesTheTables) {
  EXPECT_NEAR(ChiSquareTail(3.841, 1.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(18.307, 10.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(23.209, 10.0), 0.01, 1e-4);
  EXPECT_NEAR(ChiSquareTail(124.342, 100.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(135.807, 100.0), 0.01, 1e-4);
  // A statistic of 0 is no evidence at all.
  EXPECT_DOUBLE_EQ(ChiSquareTail(0.0, 10.0), 1.0);
}

// One test alone keeps the whole significance level; each of many gets a
// share whose union keeps it.
TEST(SidakSignificanceTest, SharesTheLevelAmongTheTests) {
  EXPECT_NEAR(SidakSignificance(1), kSignificance, 1e-15);
  EXPECT_NEAR(1.0 - std::pow(1.0 - SidakSignificance(16), 16), kSignificance,
              1e-12);
  EXPECT_LT(SidakSignificance(16), kSignificance / 15.0);
}

// The midpoint rule integrates a jump too: the uniform density of the
// unit disk, 1/π inside it and 0 outside, over a grid of 32 × 32 cells of
// the square around it, as the chi-square test of a lens integrates it.
TEST(IntegratesToOneTest, HoldsForTheUniformDisk) {
  const auto disk = [](const Imath::V2d& point) {
    return point.length2() <= 1.0 ? std::numbers::inv_pi : 0.0;
  };
  EXPECT_TRUE(IntegratesToOne(disk, {
                                        .min = Imath::V2d(-1.0),
                                        .max = Imath::V2d(1.0),
                                        .columns = 32,
                                        .rows = 32,
                                    }));
}

TEST(IntegratesToOneTest, HoldsForADensity) {
  EXPECT_TRUE(IntegratesToOne(Uniform, kUnitSquare));
}

// Twice the uniform density is no density: half of it would be missing
// from the samples, which an estimator would then count twice.
TEST(IntegratesToOneTest, FailsForTwiceADensity) {
  EXPECT_FALSE(IntegratesToOne([](const Imath::V2d& /*point*/) { return 2.0; },
                               kUnitSquare));
}

// A routine that returns its uniforms draws from the uniform density.
TEST(FollowsDensityTest, PassesTheUniformRoutine) {
  EXPECT_TRUE(FollowsDensity(
      [](const Imath::V2f& uniforms) { return Imath::V2d(uniforms); }, Uniform,
      kUnitSquare, 100000));
}

// x = √u draws from the density 2x, and passes against it: the test
// follows a density that is not uniform, and pools the sparse cells near
// x = 0.
TEST(FollowsDensityTest, PassesARampDrawnByInversion) {
  const auto ramp = [](const Imath::V2d& point) { return 2.0 * point.x; };
  const auto inversion = [](const Imath::V2f& uniforms) {
    return Imath::V2d(std::sqrt(static_cast<double>(uniforms.x)),
                      static_cast<double>(uniforms.y));
  };
  EXPECT_TRUE(FollowsDensity(inversion, ramp, kUnitSquare, 100000));
}

// The same routine claimed to draw uniformly: a sampling routine with the
// wrong density, the error the test exists to catch.
TEST(FollowsDensityTest, FailsARoutineOfAnotherDensity) {
  const auto inversion = [](const Imath::V2f& uniforms) {
    return Imath::V2d(std::sqrt(static_cast<double>(uniforms.x)),
                      static_cast<double>(uniforms.y));
  };
  EXPECT_FALSE(FollowsDensity(inversion, Uniform, kUnitSquare, 100000));
}

// A slight error fails too, given samples enough to resolve it: x = u^1.05
// against the uniform density, at a million samples.
TEST(FollowsDensityTest, FailsASlightlyWrongRoutine) {
  const auto skewed = [](const Imath::V2f& uniforms) {
    return Imath::V2d(std::pow(static_cast<double>(uniforms.x), 1.05),
                      static_cast<double>(uniforms.y));
  };
  EXPECT_FALSE(FollowsDensity(skewed, Uniform, kUnitSquare, 1000000));
}

// A sample outside the rectangle, where the density has no support, fails.
TEST(FollowsDensityTest, FailsASampleOutsideTheRectangle) {
  const auto shifted = [](const Imath::V2f& uniforms) {
    return Imath::V2d(uniforms) + Imath::V2d(0.01, 0.0);
  };
  EXPECT_FALSE(FollowsDensity(shifted, Uniform, kUnitSquare, 100000));
}

// A sample where the density is 0 fails, however few: the left half of the
// square has none of a density that lives on the right half.
TEST(FollowsDensityTest, FailsASampleWhereTheDensityIsZero) {
  const auto right_half = [](const Imath::V2d& point) {
    return point.x >= 0.5 ? 2.0 : 0.0;
  };
  EXPECT_FALSE(FollowsDensity(
      [](const Imath::V2f& uniforms) { return Imath::V2d(uniforms); },
      right_half, kUnitSquare, 1000));
}

}  // namespace
}  // namespace umbra::integrator::testing
