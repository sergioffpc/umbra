// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the chi-square test itself (see chi_square.h). The chi-square
// test judges every sampling routine. A judge that passes everything, or
// nothing, would make those tests worthless. So these tests run it on
// routines whose answer is known:
//
// - It passes routines that draw from their density.
// - It fails a routine that draws from another density.
// - It fails samples outside the density's support.
//
// The tests also check its p-values against two independent sources. One is
// the tables of the chi-square distribution. The other is the closed form
// of the tail for one and two degrees of freedom.

#include "chi_square.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"

namespace umbra::render::backend::integrator::testing {
namespace {

// Two uniforms, as a sampling routine takes them.
using UnitPoint = base::math::Point2f<base::math::UnitSquare>;

// The unit square, cut into 20 × 20 cells.
constexpr SampledRectangle kUnitSquare{
    .min = {0.0, 0.0},
    .max = {1.0, 1.0},
    .columns = 20,
    .rows = 20,
};

// The uniform density over the unit square: 1 per unit of area.
ChartDensity Uniform(const ChartPoint& /*point*/) { return ChartDensity(1.0F); }

// Draws x = √u, the inversion of the density 2x along x. y stays uniform.
ChartPoint RampInversion(const UnitPoint& uniforms) {
  return {std::sqrt(static_cast<double>(uniforms.x())),
          static_cast<double>(uniforms.y())};
}

// Returns its uniforms. It draws from the uniform density of the unit
// square.
ChartPoint Identity(const UnitPoint& uniforms) {
  return {static_cast<double>(uniforms.x()), static_cast<double>(uniforms.y())};
}

// The tail matches its closed form for two degrees of freedom, e^(−x/2),
// at five statistics from 0.5 to 40.
TEST(ChiSquareTailTest, IsExponentialForTwoDegrees) {
  for (const double statistic : {0.5, 2.0, 4.0, 10.0, 40.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 2.0), std::exp(-0.5 * statistic),
                1e-12)
        << statistic;
  }
}

// The tail matches its closed form for one degree of freedom. There χ² is
// the square of a standard normal variable, and its tail is erfc(√(x/2)).
TEST(ChiSquareTailTest, IsTheNormalTailForOneDegree) {
  for (const double statistic : {0.1, 1.0, 3.0, 9.0, 25.0}) {
    EXPECT_NEAR(ChiSquareTail(statistic, 1.0),
                std::erfc(std::sqrt(0.5 * statistic)), 1e-12)
        << statistic;
  }
}

// The tail matches the critical values of the tables (NIST/SEMATECH
// e-Handbook of Statistical Methods, §1.3.6.7.4). Each value has a tail of
// 0.05 or 0.01. The values lie on both sides of the switch from the series
// to the continued fraction.
TEST(ChiSquareTailTest, MatchesTheTables) {
  EXPECT_NEAR(ChiSquareTail(3.841, 1.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(18.307, 10.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(23.209, 10.0), 0.01, 1e-4);
  EXPECT_NEAR(ChiSquareTail(124.342, 100.0), 0.05, 1e-4);
  EXPECT_NEAR(ChiSquareTail(135.807, 100.0), 0.01, 1e-4);
  // A statistic of 0 is no evidence at all.
  EXPECT_DOUBLE_EQ(ChiSquareTail(0.0, 10.0), 1.0);
}

// The Šidák correction shares the significance level among many tests. One
// test alone keeps the whole level. Each of 16 tests gets a share, and the
// union of the 16 keeps the level.
TEST(SidakSignificanceTest, SharesTheLevelAmongTheTests) {
  EXPECT_NEAR(SidakSignificance(1), kSignificance, 1e-15);
  EXPECT_NEAR(1.0 - std::pow(1.0 - SidakSignificance(16), 16), kSignificance,
              1e-12);
  EXPECT_LT(SidakSignificance(16), kSignificance / 15.0);
}

// The midpoint rule also integrates a density with a jump. The case is the
// uniform density of the unit disk: 1/π inside and 0 outside. The grid has
// 32 × 32 cells over the square around the disk. The chi-square test of a
// lens integrates the same density.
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

// A density integrates to 1. The case is the uniform density of the unit
// square.
TEST(IntegratesToOneTest, HoldsForADensity) {
  EXPECT_TRUE(IntegratesToOne(Uniform, kUnitSquare));
}

// A function that integrates to 2 is no density, and the check fails. The
// samples would miss half of it, and an estimator would count them twice.
TEST(IntegratesToOneTest, FailsForTwiceADensity) {
  EXPECT_FALSE(IntegratesToOne(
      [](const ChartPoint& /*point*/) { return ChartDensity(2.0F); },
      kUnitSquare));
}

// The test passes a routine that draws from its density. The routine
// returns its uniforms, and the density is uniform.
TEST(FollowsDensityTest, PassesTheUniformRoutine) {
  EXPECT_TRUE(FollowsDensity(Identity, Uniform, kUnitSquare, 100000));
}

// The test follows a density that is not uniform. x = √u draws from the
// density 2x, and passes against it. The test pools the sparse cells near
// x = 0.
TEST(FollowsDensityTest, PassesARampDrawnByInversion) {
  const auto ramp = [](const ChartPoint& point) {
    return ChartDensity(static_cast<float>(2.0 * point.x()));
  };
  EXPECT_TRUE(FollowsDensity(RampInversion, ramp, kUnitSquare, 100000));
}

// The test passes a density per steradian, in a chart of polar
// coordinates. The routine draws directions over the hemisphere about +Z,
// in proportion to their cosine:
//
//   cos θ = √(1 − u),  φ = 2πv,  density cos θ / π per steradian
//
// Charted by (cos θ, φ), that density is also the chart's, and the routine
// passes. A chart by θ would need the sin θ of dω = sin θ dθ dφ.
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

// The test fails a routine of another density, the error it exists to
// catch. The ramp x = √u claims to draw uniformly.
TEST(FollowsDensityTest, FailsARoutineOfAnotherDensity) {
  EXPECT_FALSE(FollowsDensity(RampInversion, Uniform, kUnitSquare, 100000));
}

// The test fails a slight error too, given samples enough to resolve it.
// The routine draws x = u¹·⁰⁵ against the uniform density, a million times.
TEST(FollowsDensityTest, FailsASlightlyWrongRoutine) {
  const auto skewed = [](const UnitPoint& uniforms) {
    return ChartPoint(std::pow(static_cast<double>(uniforms.x()), 1.05),
                      static_cast<double>(uniforms.y()));
  };
  EXPECT_FALSE(FollowsDensity(skewed, Uniform, kUnitSquare, 1000000));
}

// The test fails a sample outside the rectangle, where the density has no
// support. The routine shifts every sample right by 0.01.
TEST(FollowsDensityTest, FailsASampleOutsideTheRectangle) {
  const auto shifted = [](const UnitPoint& uniforms) {
    return ChartPoint(static_cast<double>(uniforms.x()) + 0.01,
                      static_cast<double>(uniforms.y()));
  };
  EXPECT_FALSE(FollowsDensity(shifted, Uniform, kUnitSquare, 100000));
}

// The test fails samples where the density is 0, however few. The density
// lives on the right half of the square. The uniform routine also draws on
// the left half.
TEST(FollowsDensityTest, FailsASampleWhereTheDensityIsZero) {
  const auto right_half = [](const ChartPoint& point) {
    return point.x() >= 0.5 ? ChartDensity(2.0F) : ChartDensity();
  };
  EXPECT_FALSE(FollowsDensity(Identity, right_half, kUnitSquare, 1000));
}

}  // namespace
}  // namespace umbra::render::backend::integrator::testing
