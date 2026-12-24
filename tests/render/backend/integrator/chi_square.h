// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The chi-square test: whether a routine that draws at random really draws the
// way it says. This file owns the chi-square test and Šidák's correction.
//
// Why it matters. A renderer draws directions, points of lights and points of a
// lens at random. Each routine that draws also gives a density: how thickly its
// draws fall around each place
// (include/umbra/render/backend/density/density.h). The renderer divides each
// result by that density (include/umbra/render/backend/sampler/sampler.h).
// Suppose a routine draws twice as often on the left as on the right, but
// claims to draw evenly. The light of the left then counts twice as much as
// that of the right. The image is wrong, and more samples only make it
// smoother. Nothing in the image tells that it is wrong. So each routine is
// tested against its density directly.
//
// The test. Cut the area into cells, and draw many samples. The density says
// how many samples each cell should hold. Count how many it does hold. For
// example, 100 samples are drawn over four cells of equal size, by a routine
// that claims to draw evenly. So each cell should hold 25:
//
//   cell                     1     2     3     4
//   expected, E             25    25    25    25
//   counted, O              30    20    26    24
//   (O − E)² / E             1     1  0.04  0.04       sum: 2.08
//
// The counts are never exactly 25, since the draws are random. The question is
// whether they are farther from 25 than chance explains. The last row measures
// it. Each cell gives the square of its difference, divided by what it expects.
// The sum over the n cells is the statistic χ², chi-square:
//
//   χ² = Σᵢ (Oᵢ − Eᵢ)² / Eᵢ
//
// The p-value. How large may χ² be? Pearson found how often chance alone gives
// each size. The p-value is the probability that a correct routine gives a χ²
// at least as large as the one found. In the example, it is 0.56: more than
// half of all correct runs look worse, so nothing is wrong. Had the cells held
// 50, 10, 20 and 20, χ² would be 36. Its p-value is less than one in ten
// million, so the routine is wrong. The test fails when the p-value falls below
// a level fixed beforehand, the significance level.
//
// The p-value also depends on how many cells may vary freely. Of four counts
// that add up to 100, three may be anything, and they fix the fourth. So n
// cells have n − 1 degrees of freedom. With Q the function that ChiSquareTail
// computes:
//
//   p-value = Q((n − 1)/2, χ²/2)
//
// A small error shows too, once the samples are enough. With ten times the
// samples, a wrong routine's differences are ten times as large, and so is χ².
//
// Cells of few samples. Pearson's result needs about 5 expected samples or more
// in each cell. Cells that expect fewer lie where the density is close to 0.
// The test joins them into one cell. A sample in a cell where the density is 0
// everywhere fails the test at once, since no correct routine puts a sample
// there.
//
// The density has a total of its own. The samples have to fall somewhere, so
// the density, added up over the whole rectangle, has to be 1. That sum over
// ever smaller pieces is an integral, ∫ p dA = 1. The test checks it before it
// draws any sample.
//
// Charts. The test cuts a rectangle of the plane. A direction is not a point of
// a plane, so a test describes it by two numbers, which are its place on a
// chart. For a direction, they are cos θ, the cosine of its angle to the axis,
// and φ, the angle around the axis. On that chart, a patch of a given area
// covers the same solid angle wherever it lies. So a density per steradian is
// also the density per unit of the chart's area (InPolarCoordinates). The
// density's type says that it is one per unit of area, and one of another
// measure does not compile here.
//
// Many tests at once. A correct routine fails its test now and then, by bad
// luck alone. With a significance level of 1%, that is one test in 100. With 16
// tests, the chance that some test fails by bad luck is 1 − 0.99¹⁶ = 15%. That
// is too many false alarms. Šidák's correction makes each of the m tests more
// lenient, so that the chance of any false alarm in the whole suite is α. Each
// test takes the significance level
//
//   α' = 1 − ᵐ√(1 − α)
//
// For α = 1% and m = 16, α' is 0.063%. This file states α and m once, for every
// chi-square test of the suite.
//
// Sources:
// - Karl Pearson, "On the Criterion that a Given System of Deviations from
//   the Probable in the Case of a Correlated System of Variables is Such
//   that it Can be Reasonably Supposed to have Arisen from Random
//   Sampling", Philosophical Magazine 50(302), 1900,
//   doi:10.1080/14786440009463897. It gives the statistic and its
//   distribution.
// - Zbyněk Šidák, "Rectangular Confidence Regions for the Means of
//   Multivariate Normal Distributions", Journal of the American Statistical
//   Association 62(318), 1967, doi:10.1080/01621459.1967.10482935; the
//   correction for many tests.
// - Wenzel Jakob et al., the chi-square tests of the Mitsuba renderer's
//   sampling routines (mitsuba.chi2). This file follows their practice. A
//   grid covers a chart of the domain. The density is integrated over each
//   cell, and the cells of few expected samples are pooled.
// - William H. Press et al., "Numerical Recipes", 3rd edition, Cambridge
//   University Press, 2007, §6.2; the incomplete gamma function, by its
//   series and its continued fraction.

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/density/density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// α: the probability that a correct routine fails some chi-square test of
// the suite.
inline constexpr double kSignificance = 0.01;

// m: a number that is at least how many correct routines the suite tests, since
// only those give false alarms. Šidák's correction shares α among them. A
// number larger than the count only makes each test a little less strict. A
// number smaller than the count would give more false alarms than α.
inline constexpr int kChiSquareTests = 16;

// The fewest samples that a cell must expect to stay a cell of its own. The
// test joins the cells that expect fewer into one.
inline constexpr double kFewestExpected = 5.0;

// How far from 1 a density may add up to over its rectangle. The tolerance
// covers two errors: the sum has a finite number of pieces, and the densities
// are floats.
inline constexpr double kIntegralTolerance = 1e-3;

// The plane that a test cuts into cells. Each sample is a point of it,
// whatever the sample is: a point of a lens, an offset in a pixel, or a
// direction on its chart (see the file's description).
struct Chart {};

// A point of the chart, in double, as the test bins and integrates it.
using ChartPoint = base::math::Point2d<Chart>;

// A density over the chart, per unit of its area. The unit follows the
// coordinates: per square meter of a lens, or per square pixel of a
// filter's offsets.
using ChartDensity = density::AreaDensity<Chart>;

// The density a routine claims to draw from, at a point of the chart.
using DensityAt = std::function<ChartDensity(const ChartPoint&)>;

// `density`, per steradian, as a density on the chart (cos θ, φ) of its
// directions, φ in radians. The number stays the same. A small patch of the
// chart covers as much solid angle as it has area: dω = d(cos θ) dφ.
template <typename Space>
[[nodiscard]] ChartDensity InPolarCoordinates(
    density::SolidAngleDensity<Space> density) {
  return ChartDensity(density.Value());
}

// The routine under test. It turns two random numbers, spread evenly over
// [0, 1), into a point of the chart.
using PlaneSampler = std::function<ChartPoint(
    const base::math::Point2f<base::math::UnitSquare>&)>;

// The rectangle that a routine draws into, and the grid of cells in which the
// test counts the samples. The rectangle covers every place where the density
// is above 0.
struct SampledRectangle {
  // The corner of least coordinates.
  ChartPoint min{0.0, 0.0};
  // The corner of greatest coordinates.
  ChartPoint max{1.0, 1.0};
  // How many cells cut it along x.
  std::int32_t columns = 1;
  // How many cells cut it along y.
  std::int32_t rows = 1;
};

// The significance level α' of each of `tests` tests that share α. It is
// 1 − ᵐ√(1 − α), with m = `tests`.
[[nodiscard]] double SidakSignificance(int tests);

// The p-value of `statistic`: the probability that a correct routine gives a
// χ² at least as large, with `degrees` degrees of freedom. With k the degrees
// and x the statistic, it is Q(k/2, x/2). Q is called the regularized upper
// incomplete gamma function.
[[nodiscard]] double ChiSquareTail(double statistic, double degrees);

// `density` added up over the rectangle from `min` to `max`: ∫ p dA. The
// function cuts the rectangle into a fine grid, and takes the density in the
// middle of each piece, times the area of the piece. This is the midpoint
// rule. It also works for a density that jumps, such as one that is even over
// a disk and 0 around it.
[[nodiscard]] double Integrate(const DensityAt& density, const ChartPoint& min,
                               const ChartPoint& max);

// Whether `density` adds up to 1 over `rectangle`, within kIntegralTolerance.
[[nodiscard]] ::testing::AssertionResult IntegratesToOne(
    const DensityAt& density, const SampledRectangle& rectangle);

// Whether the points that `sampler` draws fall as `density` says over
// `rectangle`. The sampler draws `samples` points from the random numbers of
// SeededUniforms. The answer is yes when all of these hold:
// - the density adds up to 1 over the rectangle;
// - every point lies in the rectangle;
// - no point lies in a cell where the density adds up to 0;
// - the p-value of the chi-square test is at least the SidakSignificance of
//   kChiSquareTests.
//
// A failure says why. A failed chi-square test gives the statistic and its
// p-value.
[[nodiscard]] ::testing::AssertionResult FollowsDensity(
    const PlaneSampler& sampler, const DensityAt& density,
    const SampledRectangle& rectangle, std::size_t samples);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
