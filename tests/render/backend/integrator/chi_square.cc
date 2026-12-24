// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the chi-square test of chi_square.h runs. FollowsDensity takes five
// steps:
//
// 1. Check that the density adds up to 1 over the rectangle.
// 2. Add up the density over each cell, for the number of samples it expects.
// 3. Draw the samples, and count those that land in each cell.
// 4. Join the cells that expect too few samples.
// 5. Compute χ² and its p-value.
//
// The p-value comes from the function Q, the incomplete gamma function. No
// short formula gives it. Two long sums do, and each is quick where the other
// is slow: a series for small arguments, and a continued fraction for large
// ones.

#include "chi_square.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "seeded_uniforms.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"

namespace umbra::render::backend::integrator::testing {
namespace {

// The pieces per side into which Integrate cuts a cell. Integrate takes the
// density in the middle of each piece, 32² times per cell. So it places a jump
// of the density, such as a disk's edge, within a thirty-second of a cell.
constexpr int kMidpoints = 32;

// When the series and the continued fraction stop: once a term changes the
// result by less than this fraction of the result.
constexpr double kGammaTolerance = 1e-15;
// The most terms either one takes. Any argument here needs far fewer.
constexpr int kGammaTerms = 10000;

// P(a, x) = 1 − Q(a, x), as a sum of ever smaller terms. The function is
// called the regularized lower incomplete gamma function. The sum needs few
// terms for x < a + 1:
//
//   P(a, x) = e⁻ˣ xᵃ / Γ(a + 1) · Σₙ xⁿ / ((a + 1)⋯(a + n))
double LowerGammaSeries(double shape, double x) {
  double term = 1.0 / shape;
  double sum = term;
  for (int n = 1; n < kGammaTerms; ++n) {
    term *= x / (shape + n);
    sum += term;
    if (std::fabs(term) < std::fabs(sum) * kGammaTolerance) {
      break;
    }
  }
  return sum * std::exp((shape * std::log(x)) - x - std::lgamma(shape));
}

// Q(a, x), as a continued fraction: a fraction whose denominator holds another
// fraction, and so on. The modified Lentz method computes it from the outside
// in. It needs few terms for x ≥ a + 1.
double UpperGammaFraction(double shape, double x) {
  constexpr double kTiny = std::numeric_limits<double>::min() / kGammaTolerance;
  double b = x + 1.0 - shape;
  double c = 1.0 / kTiny;
  double d = 1.0 / b;
  double fraction = d;
  for (int n = 1; n < kGammaTerms; ++n) {
    const double a = -n * (n - shape);
    b += 2.0;
    d = (a * d) + b;
    d = std::fabs(d) < kTiny ? kTiny : d;
    c = b + (a / c);
    c = std::fabs(c) < kTiny ? kTiny : c;
    d = 1.0 / d;
    const double delta = d * c;
    fraction *= delta;
    if (std::fabs(delta - 1.0) < kGammaTolerance) {
      break;
    }
  }
  return fraction * std::exp((shape * std::log(x)) - x - std::lgamma(shape));
}

// One cell of the test: the samples it holds and those it expects.
struct Cell {
  // O: the samples that landed in the cell.
  double observed = 0.0;
  // E: the density added up over the cell, times the number of samples.
  double expected = 0.0;
};

// The number of the cell of `rectangle` that `point` lands in, counted row by
// row from 0. It is −1 when the point lies outside the rectangle, or is not a
// number. A point on the rectangle's greatest edge belongs to the last cell.
std::ptrdiff_t CellOf(const SampledRectangle& rectangle,
                      const ChartPoint& point) {
  // Where the point lies across the rectangle, from 0 to 1 along each axis.
  const double across_x =
      (point.x() - rectangle.min.x()) / (rectangle.max.x() - rectangle.min.x());
  const double across_y =
      (point.y() - rectangle.min.y()) / (rectangle.max.y() - rectangle.min.y());
  // A NaN fails every comparison, so the negated test puts it outside.
  if (!(across_x >= 0.0 && across_x <= 1.0 && across_y >= 0.0 &&
        across_y <= 1.0)) {
    return -1;
  }
  const auto column = std::min<std::int32_t>(
      static_cast<std::int32_t>(across_x * rectangle.columns),
      rectangle.columns - 1);
  const auto row = std::min<std::int32_t>(
      static_cast<std::int32_t>(across_y * rectangle.rows), rectangle.rows - 1);
  return (static_cast<std::ptrdiff_t>(row) * rectangle.columns) + column;
}

// The cells of `rectangle` before any sample is drawn. Each holds how many
// samples it expects, of `samples` drawn as `density` says.
std::vector<Cell> ExpectedCells(const DensityAt& density,
                                const SampledRectangle& rectangle,
                                std::size_t samples) {
  // The size of a cell along x and along y.
  const double width =
      (rectangle.max.x() - rectangle.min.x()) / rectangle.columns;
  const double height =
      (rectangle.max.y() - rectangle.min.y()) / rectangle.rows;
  std::vector<Cell> cells;
  cells.reserve(static_cast<std::size_t>(rectangle.columns) *
                static_cast<std::size_t>(rectangle.rows));
  for (std::int32_t row = 0; row < rectangle.rows; ++row) {
    for (std::int32_t column = 0; column < rectangle.columns; ++column) {
      const ChartPoint low(rectangle.min.x() + (column * width),
                           rectangle.min.y() + (row * height));
      const ChartPoint high(low.x() + width, low.y() + height);
      cells.push_back({
          .observed = 0.0,
          .expected =
              static_cast<double>(samples) * Integrate(density, low, high),
      });
    }
  }
  return cells;
}

// The cells that the test counts. A cell that expects kFewestExpected samples
// or more stays alone. The others join into one, the pool. When the pool
// itself expects fewer, it joins the cell kept that expects the fewest. So
// every cell expects enough samples for the p-value to hold.
std::vector<Cell> Pooled(std::vector<Cell> cells) {
  std::ranges::sort(cells, {}, &Cell::expected);
  Cell pool;
  std::vector<Cell> kept;
  for (const Cell& cell : cells) {
    if (cell.expected < kFewestExpected) {
      pool.observed += cell.observed;
      pool.expected += cell.expected;
    } else {
      kept.push_back(cell);
    }
  }
  if (pool.expected <= 0.0) {
    return kept;
  }
  if (pool.expected < kFewestExpected && !kept.empty()) {
    kept.front().observed += pool.observed;
    kept.front().expected += pool.expected;
    return kept;
  }
  kept.push_back(pool);
  return kept;
}

// `point` as "(x, y)", for a failure's message.
template <typename Space, typename T>
std::string Text(const base::math::Point2<Space, T>& point) {
  std::ostringstream text;
  text << '(' << point.x() << ", " << point.y() << ')';
  return text.str();
}

}  // namespace

double SidakSignificance(int tests) {
  return 1.0 - std::pow(1.0 - kSignificance, 1.0 / tests);
}

double ChiSquareTail(double statistic, double degrees) {
  const double shape = 0.5 * degrees;
  const double x = 0.5 * statistic;
  if (x <= 0.0) {
    return 1.0;
  }
  return x < shape + 1.0 ? 1.0 - LowerGammaSeries(shape, x)
                         : UpperGammaFraction(shape, x);
}

double Integrate(const DensityAt& density, const ChartPoint& min,
                 const ChartPoint& max) {
  // The step between midpoints along x and along y.
  const double step_x = (max.x() - min.x()) / kMidpoints;
  const double step_y = (max.y() - min.y()) / kMidpoints;
  double sum = 0.0;
  for (int row = 0; row < kMidpoints; ++row) {
    for (int column = 0; column < kMidpoints; ++column) {
      const ChartDensity here = density({min.x() + ((column + 0.5) * step_x),
                                         min.y() + ((row + 0.5) * step_y)});
      sum += static_cast<double>(here.Value());
    }
  }
  return sum * step_x * step_y;
}

::testing::AssertionResult IntegratesToOne(const DensityAt& density,
                                           const SampledRectangle& rectangle) {
  // The density adds up cell by cell, as in FollowsDensity.
  const std::vector<Cell> cells = ExpectedCells(density, rectangle, 1);
  double integral = 0.0;
  for (const Cell& cell : cells) {
    integral += cell.expected;
  }
  if (std::fabs(integral - 1.0) > kIntegralTolerance) {
    return ::testing::AssertionFailure()
           << "the density integrates to " << integral
           << " over the rectangle, not to 1";
  }
  return ::testing::AssertionSuccess();
}

::testing::AssertionResult FollowsDensity(const PlaneSampler& sampler,
                                          const DensityAt& density,
                                          const SampledRectangle& rectangle,
                                          std::size_t samples) {
  if (::testing::AssertionResult integral = IntegratesToOne(density, rectangle);
      !integral) {
    return integral;
  }
  std::vector<Cell> cells = ExpectedCells(density, rectangle, samples);
  SeededUniforms uniforms;
  for (std::size_t sample = 0; sample < samples; ++sample) {
    const base::math::Point2f<base::math::UnitSquare> drawn_from =
        uniforms.NextPair();
    const ChartPoint point = sampler(drawn_from);
    const std::ptrdiff_t index = CellOf(rectangle, point);
    if (index < 0) {
      return ::testing::AssertionFailure()
             << "sample " << sample << ", drawn from " << Text(drawn_from)
             << ", lies at " << Text(point) << ", outside the rectangle";
    }
    Cell& cell = cells.at(static_cast<std::size_t>(index));
    if (cell.expected <= 0.0) {
      return ::testing::AssertionFailure()
             << "sample " << sample << ", drawn from " << Text(drawn_from)
             << ", lies at " << Text(point) << ", where the density is 0";
    }
    cell.observed += 1.0;
  }
  const std::vector<Cell> tested = Pooled(std::move(cells));
  // A single cell holds every sample, whatever the density. It tests nothing.
  if (tested.size() < 2) {
    return ::testing::AssertionFailure()
           << "the grid leaves " << tested.size()
           << " cell after pooling: cut the rectangle finer";
  }
  double statistic = 0.0;
  for (const Cell& cell : tested) {
    const double deviation = cell.observed - cell.expected;
    statistic += deviation * deviation / cell.expected;
  }
  const auto degrees = static_cast<double>(tested.size()) - 1.0;
  const double p_value = ChiSquareTail(statistic, degrees);
  const double significance = SidakSignificance(kChiSquareTests);
  if (p_value < significance) {
    return ::testing::AssertionFailure()
           << "the samples do not follow the density: chi-square " << statistic
           << " over " << degrees << " degrees of freedom, " << "p-value "
           << p_value << " below " << significance;
  }
  return ::testing::AssertionSuccess()
         << "chi-square " << statistic << " over " << degrees
         << " degrees of freedom, p-value " << p_value;
}

}  // namespace umbra::render::backend::integrator::testing
