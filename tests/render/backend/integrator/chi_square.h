// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that a sampling routine draws from the density it claims. The
// test checks two things. The density integrates to 1. A histogram of the
// routine's samples follows the density, by Pearson's chi-square
// goodness-of-fit test.
//
// Why it matters. A Monte Carlo estimator divides each sample's
// contribution by the density p it was drawn with, f(X) / p(X)
// (include/umbra/render/backend/sampler/sampler.h). The estimator converges to
// ∫ f only if the samples really follow p. Suppose a routine draws from another
// density q while its caller divides by p. The estimator then converges to ∫ f
// q / p instead. That image is wrong, and more samples only make it smoother.
// Nothing in a rendered image tells the two apart. So the test checks each
// sampling routine against its density directly.
//
// The density. p is a density over a rectangle of the plane, per unit of
// its area. Over its support, ∫ p dA = 1, and the rectangle covers that
// support. The type of p says so
// (include/umbra/render/backend/density/density.h). A density of another
// measure does not compile here.
//
// A routine of another domain is checked through a chart of that domain.
// Directions, for instance, are charted by their polar coordinates
// (cos θ, φ). Since dω = d(cos θ) dφ, a density per unit solid angle is also
// one per unit of the chart's area (InPolarCoordinates). A density that does
// not integrate to 1 over the rectangle fails the test before any sample is
// drawn.
//
// The test. The test cuts the rectangle into a grid of n cells. It draws N
// samples from independent uniforms (seeded_uniforms.h). Oᵢ samples land in
// cell i, and Eᵢ = N ∫_cell p dA are expected there. If the samples follow
// p, this statistic follows the chi-square distribution of n − 1 degrees of
// freedom, for large Eᵢ:
//
//   χ² = Σᵢ (Oᵢ − Eᵢ)² / Eᵢ
//
// One degree of freedom is lost because the Oᵢ sum to N. The p-value is the
// distribution's upper tail, P = Q((n − 1)/2, χ²/2). It is the probability
// that a correct routine gives a statistic at least this large. The test
// fails when the p-value falls below the significance level.
//
// A routine that draws from another density gives Oᵢ that drift from Eᵢ by a
// fraction of N. So χ² grows with N. With enough samples, any difference
// that the cells resolve fails the test.
//
// The chi-square approximation needs about 5 expected samples or more in
// each cell. Cells expected to hold fewer lie where the density is close to
// 0. The test pools them into one cell. A sample in a cell where the density
// integrates to 0 fails the test outright. No correct routine can put a
// sample there.
//
// Many tests at once. Each test of a correct routine fails with probability
// α, the significance level. A suite of m tests fails somewhere with a
// larger probability:
//
//   1 − (1 − α)ᵐ
//
// Šidák's correction tests each one at a smaller level α'. Then the chance
// that any of them fails stays α:
//
//   α' = 1 − ᵐ√(1 − α)
//
// This file states α and m once, for every chi-square test of the suite.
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

// m: a bound on how many chi-square tests the suite runs. Šidák's
// correction shares α among them. A bound larger than the count only makes
// each test a little less strict. The bound must stay at least the count.
inline constexpr int kChiSquareTests = 16;

// The fewest expected samples a cell needs to stay alone. A cell expected
// to hold fewer is pooled.
inline constexpr double kFewestExpected = 5.0;

// How far from 1 the integral of a density over its rectangle may lie. The
// tolerance covers the error of numerical integration and of float
// densities.
inline constexpr double kIntegralTolerance = 1e-3;

// The plane on which a test charts a routine's domain. The test reads the
// coordinates of each sample as a point of this plane, whatever their
// space: a lens's points or a filter's offsets. The test cuts its grid in
// this plane.
struct Chart {};

// A point of the chart, in double, as the test bins and integrates it.
using ChartPoint = base::math::Point2d<Chart>;

// A density over the chart, per unit of its area. The unit follows the
// coordinates: per square meter of a lens, or per square pixel of a
// filter's offsets.
using ChartDensity = density::AreaDensity<Chart>;

// The density a routine claims to draw from, at a point of the chart.
using DensityAt = std::function<ChartDensity(const ChartPoint&)>;

// Charts `density`, per steradian, by the polar coordinates (cos θ, φ) of
// its directions, φ in radians. The number stays the same per unit of the
// chart's area, since dω = d(cos θ) dφ.
template <typename Space>
[[nodiscard]] ChartDensity InPolarCoordinates(
    density::SolidAngleDensity<Space> density) {
  return ChartDensity(density.Value());
}

// A sampling routine of the plane. It draws a point of the chart from two
// uniforms of the unit square.
using PlaneSampler = std::function<ChartPoint(
    const base::math::Point2f<base::math::UnitSquare>&)>;

// The rectangle a routine draws into, and the grid of cells that the test
// counts samples in. The rectangle covers the density's support.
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

// The probability that a chi-square variable of `degrees` degrees of
// freedom is at least `statistic`: Q(k/2, x/2), the regularized upper
// incomplete gamma function.
[[nodiscard]] double ChiSquareTail(double statistic, double degrees);

// ∫ `density` dA over the rectangle from `min` to `max`. The midpoint rule
// on a fine grid computes it. That rule converges for a density with jumps
// too, such as the indicator of a disk.
[[nodiscard]] double Integrate(const DensityAt& density, const ChartPoint& min,
                               const ChartPoint& max);

// Whether `density` integrates to 1, within kIntegralTolerance, over
// `rectangle`.
[[nodiscard]] ::testing::AssertionResult IntegratesToOne(
    const DensityAt& density, const SampledRectangle& rectangle);

// Whether the points that `sampler` draws follow `density` over
// `rectangle`. The sampler draws `samples` points from the uniforms of
// SeededUniforms. The fit holds when:
//
// - the density integrates to 1 over the rectangle;
// - every point lies in the rectangle;
// - no point lies in a cell where the density integrates to 0;
// - the chi-square test does not reject the fit at the
//   SidakSignificance of kChiSquareTests.
//
// A failure says why. A failed chi-square test gives the statistic and its
// p-value.
[[nodiscard]] ::testing::AssertionResult FollowsDensity(
    const PlaneSampler& sampler, const DensityAt& density,
    const SampledRectangle& rectangle, std::size_t samples);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
