// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that a sampling routine draws from the density it claims: that
// the density integrates to 1, and that a histogram of the routine's
// samples follows it, by Pearson's chi-square goodness-of-fit test.
//
// Why it matters. A Monte Carlo estimator divides each sample's
// contribution by the density p it was drawn with, f(X) / p(X) (see
// include/umbra/sampling/sampler.h). It converges to ∫ f only if the
// samples really follow p: a routine that draws from some other density q
// while its caller divides by p converges to ∫ f q / p instead, a wrong
// image that more samples only make smoother. Nothing in a rendered image
// tells the two apart, so each sampling routine is checked against its
// density directly.
//
// The density. p is a probability density over a rectangle of the plane,
// per unit of its area: ∫ p dA = 1 over its support, which the rectangle
// covers. Its type says so (include/umbra/sampling/density.h): a density of
// another measure does not compile here. A routine of another domain is
// checked through a chart of it: directions, for instance, through their
// polar coordinates (cos θ, φ), in which a density per unit solid angle is
// also one per unit area, since dω = d(cos θ) dφ (InPolarCoordinates). A
// density that does not integrate to 1 over the rectangle fails the test
// before any sample is drawn.
//
// The test. The rectangle is cut into a grid of n cells. N samples are drawn
// from independent uniforms (seeded_uniforms.h), and Oᵢ of them land in
// cell i, where Eᵢ = N ∫_cell p dA are expected. If the samples follow p,
// the statistic
//
//   χ² = Σᵢ (Oᵢ − Eᵢ)² / Eᵢ
//
// follows, for large Eᵢ, the chi-square distribution of n − 1 degrees of
// freedom (one is lost because the Oᵢ sum to N). Its upper tail, the
// probability P = Q((n − 1)/2, χ²/2) that a correct routine gives a
// statistic at least this large, is the p-value; the test fails when it
// falls below the significance level. A routine drawing from another density
// gives Oᵢ that drift from Eᵢ by a fraction of N, and χ² grows with N: with
// enough samples, any difference the cells resolve fails.
//
// The approximation by the chi-square distribution needs about 5 expected
// samples in each cell or more: cells expected to hold fewer, where the
// density is close to 0, are pooled into one, and a sample in a cell where
// the density is exactly 0 fails the test outright, since no correct
// routine can put it there.
//
// Many tests at once. At a significance level α, each test of a correct
// routine fails with probability α; a suite of m of them fails somewhere
// with probability 1 − (1 − α)^m. Šidák's correction tests each at
// α' = 1 − (1 − α)^(1/m), which keeps the chance that any of them fails at
// α. α and m are stated once, here, for every chi-square test of the suite.
//
// Sources:
// - Karl Pearson, "On the Criterion that a Given System of Deviations from
//   the Probable in the Case of a Correlated System of Variables is Such
//   that it Can be Reasonably Supposed to have Arisen from Random
//   Sampling", Philosophical Magazine 50(302), 1900,
//   doi:10.1080/14786440009463897; the statistic and its distribution.
// - Zbyněk Šidák, "Rectangular Confidence Regions for the Means of
//   Multivariate Normal Distributions", Journal of the American Statistical
//   Association 62(318), 1967, doi:10.1080/01621459.1967.10482935; the
//   correction for many tests.
// - Wenzel Jakob et al., the chi-square tests of the Mitsuba renderer's
//   sampling routines (mitsuba.chi2), the practice this follows: a grid
//   over a chart of the domain, the density integrated over each cell, and
//   the cells of few expected samples pooled.
// - William H. Press et al., "Numerical Recipes", 3rd edition, Cambridge
//   University Press, 2007, §6.2; the incomplete gamma function, by its
//   series and its continued fraction.

#pragma once

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>

#include "umbra/core/safety.h"
#include "umbra/math/plane.h"
#include "umbra/math/spaces.h"
#include "umbra/sampling/density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// α: the chance that a correct routine fails some chi-square test of the
// suite.
inline constexpr double kSignificance = 0.01;

// m: a bound on how many chi-square tests the suite runs, over which α is
// shared by Šidák's correction. A bound larger than the count only makes
// each test a little less strict; raise it when the suite outgrows it.
inline constexpr int kChiSquareTests = 16;

// The fewest expected samples a cell keeps alone: below, it is pooled.
inline constexpr double kFewestExpected = 5.0;

// How far from 1 the integral of a density over its rectangle may lie,
// numerical integration and float densities included.
inline constexpr double kIntegralTolerance = 1e-3;

// The plane a test charts a routine's domain on: the coordinates of its
// samples, whatever space they belong to, a lens's points or a filter's
// offsets, read as a point of this plane, in which the test cuts its grid.
struct Chart {};

// A point of the chart, in double, as the test bins and integrates it.
using ChartPoint = math::Point2d<Chart>;

// A density over the chart, per unit of its area: per square meter of a
// lens, or per square pixel of a filter's offsets, as its coordinates are.
using ChartDensity = sampling::AreaDensity<Chart>;

// The density a routine claims to draw from, at a point of the chart.
using DensityAt = std::function<ChartDensity(const ChartPoint&)>;

// `density`, per steradian, of directions charted by their polar
// coordinates (cos θ, φ), φ in radians: the same number per unit of the
// chart's area, since dω = d(cos θ) dφ.
template <typename Space>
[[nodiscard]] ChartDensity InPolarCoordinates(
    sampling::SolidAngleDensity<Space> density) {
  return ChartDensity(density.Value());
}

// A sampling routine of the plane: the point of the chart it draws from two
// uniforms of the unit square.
using PlaneSampler =
    std::function<ChartPoint(const math::Point2f<math::UnitSquare>&)>;

// The rectangle a routine draws into, which covers its density's support,
// and the grid of cells the test counts its samples in.
struct SampledRectangle {
  // Its corner of least coordinates.
  ChartPoint min{0.0, 0.0};
  // Its corner of greatest coordinates.
  ChartPoint max{1.0, 1.0};
  // How many cells cut it along x.
  std::int32_t columns = 1;
  // How many cells cut it along y.
  std::int32_t rows = 1;
};

// The significance level α' of each of `tests` tests that share α:
// 1 − (1 − α)^(1/tests).
[[nodiscard]] double SidakSignificance(int tests);

// The probability that a chi-square variable of `degrees` degrees of
// freedom is at least `statistic`: Q(k/2, x/2), the regularized upper
// incomplete gamma function.
[[nodiscard]] double ChiSquareTail(double statistic, double degrees);

// ∫ `density` dA over the rectangle from `min` to `max`, by the midpoint
// rule on a fine grid, which converges for a density with jumps too, such
// as the indicator of a disk.
[[nodiscard]] double Integrate(const DensityAt& density, const ChartPoint& min,
                               const ChartPoint& max);

// Whether `density` integrates to 1, within kIntegralTolerance, over
// `rectangle`.
[[nodiscard]] ::testing::AssertionResult IntegratesToOne(
    const DensityAt& density, const SampledRectangle& rectangle);

// Whether `samples` points that `sampler` draws, from the uniforms of
// SeededUniforms, follow `density` over `rectangle`: the density integrates
// to 1 there, every point lies in it, none where the density is 0, and the
// chi-square test does not reject the fit at SidakSignificance of
// kChiSquareTests. A failure says why, with the statistic and its p-value.
[[nodiscard]] ::testing::AssertionResult FollowsDensity(
    const PlaneSampler& sampler, const DensityAt& density,
    const SampledRectangle& rectangle, std::size_t samples);

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
