// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the chi-square test itself (see chi_square.h). The chi-square test
// judges every routine that draws at random. A judge that passes everything, or
// nothing, would make those tests worthless. So these tests run it on routines
// whose answer is known:
//
// - It passes routines that draw as their density says.
// - It fails a routine that draws in another way.
// - It fails samples that lie where the density is 0.
//
// The tests also check its p-values against two other sources. One is the
// printed tables of the chi-square distribution. The other is the short formula
// that the p-value has for one and for two degrees of freedom.

#include "chi_square.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"

namespace umbra::render::backend::integrator::testing {
namespace {

// Two random numbers of [0, 1), as a routine under test takes them.
using UnitPoint = base::math::Point2f<base::math::UnitSquare>;

// The unit square, cut into 20 × 20 cells.
constexpr SampledRectangle kUnitSquare{
    .min = {0.0, 0.0},
    .max = {1.0, 1.0},
    .columns = 20,
    .rows = 20,
};

// The density of draws spread evenly over the unit square: 1 per unit of area.
ChartDensity Uniform(const ChartPoint& /*point*/) { return ChartDensity(1.0F); }

// Draws x = √u, and y evenly. The root moves the draws toward 1: x is below ½
// only when u is below ¼. So the draws have the density 2x, a ramp from 0 to 2.
ChartPoint RampInversion(const UnitPoint& uniforms) {
  return {std::sqrt(static_cast<double>(uniforms.x())),
          static_cast<double>(uniforms.y())};
}

// Returns its two random numbers as they are, so it draws evenly over the unit
// square.
ChartPoint Identity(const UnitPoint& uniforms) {
  return {static_cast<double>(uniforms.x()), static_cast<double>(uniforms.y())};
}

// The p-value matches its short formula for two degrees of freedom, e^(−x/2).
// The case is five statistics x, from 0.5 to 40.
TEST(ChiSquareTailTest, IsExponentialForTwoDegrees) {
  for (const double statistic : {0.5, 2.0, 4.0, 10.0, 40.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 2.0), std::exp(-0.5 * statistic),
                1e-12)
        << statistic;
  }
}

// The p-value matches its short formula for one degree of freedom,
// erfc(√(x/2)). There, χ² is the square of one number that follows the bell
// curve, and erfc is the area under the ends of that curve. The case is five
// statistics x, from 0.1 to 25.
TEST(ChiSquareTailTest, IsTheNormalTailForOneDegree) {
  for (const double statistic : {0.1, 1.0, 3.0, 9.0, 25.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 1.0),
                std::erfc(std::sqrt(0.5 * statistic)), 1e-12)
        << statistic;
  }
}

// The p-value matches the printed tables (NIST/SEMATECH e-Handbook of
// Statistical Methods, §1.3.6.7.4). The tables give the statistics whose
// p-value is 0.05 or 0.01. The case is five of them, for 1, 10 and 100 degrees
// of freedom.
TEST(ChiSquareTailTest, MatchesTheTables) {
  EXPECT_NEAR(ChiSquareTail(3.841, 1.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(18.307, 10.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(23.209, 10.0), 0.01, 1e-4);
  EXPECT_NEAR(ChiSquareTail(124.342, 100.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(135.807, 100.0), 0.01, 1e-4);
  // A statistic of 0 is no evidence at all.
  EXPECT_DOUBLE_EQ(ChiSquareTail(0.0, 10.0), 1.0);
}

// Šidák's correction shares the significance level among many tests. One test
// alone keeps the whole level. Each of 16 tests gets a share, and the chance
// that any of the 16 fails is the whole level again.
TEST(SidakSignificanceTest, SharesTheLevelAmongTheTests) {
  EXPECT_NEAR(SidakSignificance(1), kSignificance, 1e-15);
  EXPECT_NEAR(1.0 - std::pow(1.0 - SidakSignificance(16), 16), kSignificance,
              1e-12);
  EXPECT_LT(SidakSignificance(16), kSignificance / 15.0);
}

// A density that jumps also adds up to 1. The case is draws spread evenly over
// a disk of radius 1: the density is 1/π inside and 0 outside. The grid has
// 32 × 32 cells over the square around the disk. The chi-square test of a lens
// adds up the same density.
TEST(IntegratesToOneTest, HoldsForTheUniformDisk) {
  const auto disk = [](const ChartPoint& point) {
    return (point.x() * point.x()) + (point.y() * point.y()) <= 1.0
               ? ChartDensity(std::numbers::inv_pi_v<float>)
               : ChartDensity();
  };
  EXPECT_TRUE(IntegratesToOne(disk, {
                                        .min = {-1.0, -1.0},
                                        .max = {1.0, 1.0},
                                        .columns = 32,
                                        .rows = 32,
                                    }));
}

// A density adds up to 1. The case is the even density of the unit square.
TEST(IntegratesToOneTest, HoldsForADensity) {
  EXPECT_TRUE(IntegratesToOne(Uniform, kUnitSquare));
}

// The check fails for a function that adds up to 2, which is no density. A
// renderer that divided by it would halve the light.
TEST(IntegratesToOneTest, FailsForTwiceADensity) {
  EXPECT_FALSE(IntegratesToOne(
      [](const ChartPoint& /*point*/) { return ChartDensity(2.0F); },
      kUnitSquare));
}

// The test passes a routine that draws as its density says. The case draws
// evenly, and claims to.
TEST(FollowsDensityTest, PassesTheUniformRoutine) {
  EXPECT_TRUE(FollowsDensity(Identity, Uniform, kUnitSquare, 100000));
}

// The test also passes a routine whose density is not even. The case is
// x = √u, which draws with the density 2x.
TEST(FollowsDensityTest, PassesARampDrawnByInversion) {
  const auto ramp = [](const ChartPoint& point) {
    return ChartDensity(static_cast<float>(2.0 * point.x()));
  };
  EXPECT_TRUE(FollowsDensity(RampInversion, ramp, kUnitSquare, 100000));
}

// The test passes a routine that draws directions, on the chart (cos θ, φ).
// The routine draws over the hemisphere about +Z, more thickly the closer a
// direction is to +Z. With u and v its two random numbers:
//
//   cos θ = √(1 − u),  φ = 2πv,  density cos θ / π per steradian
//
// On that chart, the density per steradian is also the density per unit of
// area, so the routine passes. A chart of θ itself would need a factor sin θ,
// since dω = sin θ dθ dφ.
TEST(FollowsDensityTest, PassesDirectionsInPolarCoordinates) {
  constexpr double kTurn = 2.0 * std::numbers::pi;
  const auto cosine_weighted = [](const UnitPoint& uniforms) {
    return ChartPoint(std::sqrt(1.0 - static_cast<double>(uniforms.x())),
                      kTurn * static_cast<double>(uniforms.y()));
  };
  const auto density = [](const ChartPoint& point) {
    return InPolarCoordinates(density::SolidAngleDensity<base::math::World>(
        static_cast<float>(point.x() * std::numbers::inv_pi)));
  };
  EXPECT_TRUE(FollowsDensity(cosine_weighted, density,
                             {
                                 .min = {0.0, 0.0},
                                 .max = {1.0, kTurn},
                                 .columns = 20,
                                 .rows = 20,
                             },
                             100000));
}

// The test fails a routine that draws in another way than it claims, the error
// that it exists to catch. The case is the ramp x = √u, which claims to draw
// evenly.
TEST(FollowsDensityTest, FailsARoutineOfAnotherDensity) {
  EXPECT_FALSE(FollowsDensity(RampInversion, Uniform, kUnitSquare, 100000));
}

// The test fails a slight error too, when the samples are enough to show it.
// The case draws x = u¹·⁰⁵, claims to draw evenly, and takes a million
// samples.
TEST(FollowsDensityTest, FailsASlightlyWrongRoutine) {
  const auto skewed = [](const UnitPoint& uniforms) {
    return ChartPoint(std::pow(static_cast<double>(uniforms.x()), 1.05),
                      static_cast<double>(uniforms.y()));
  };
  EXPECT_FALSE(FollowsDensity(skewed, Uniform, kUnitSquare, 1000000));
}

// The test fails a sample outside the rectangle. The case shifts every sample
// right by 0.01.
TEST(FollowsDensityTest, FailsASampleOutsideTheRectangle) {
  const auto shifted = [](const UnitPoint& uniforms) {
    return ChartPoint(static_cast<double>(uniforms.x()) + 0.01,
                      static_cast<double>(uniforms.y()));
  };
  EXPECT_FALSE(FollowsDensity(shifted, Uniform, kUnitSquare, 100000));
}

// The test fails samples where the density is 0, however few. In the case, the
// density is 0 on the left half of the square, and the routine draws there
// too.
TEST(FollowsDensityTest, FailsASampleWhereTheDensityIsZero) {
  const auto right_half = [](const ChartPoint& point) {
    return point.x() >= 0.5 ? ChartDensity(2.0F) : ChartDensity();
  };
  EXPECT_FALSE(FollowsDensity(Identity, right_half, kUnitSquare, 1000));
}

}  // namespace
}  // namespace umbra::render::backend::integrator::testing
