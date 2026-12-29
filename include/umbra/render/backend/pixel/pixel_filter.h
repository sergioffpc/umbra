// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter: where around a pixel's center each of its samples lands.
// Every device places its camera rays with it. This file owns what a pixel
// filter is, and how samples are drawn from one.
//
// The problem. A pixel holds one color, but the light that reaches the film
// changes inside the pixel. Suppose each pixel took the light at its center
// alone. Two things go wrong:
//
// - A slanted edge comes out as stairs. Each pixel is wholly on one side of the
//   edge or wholly on the other.
// - Fine detail comes out as a pattern that is not there. Take stripes that
//   repeat every 1.1 pixels. From one pixel center to the next, the stripes
//   move on by 0.1 of a pixel. After 11 pixels they are back where they
//   started. The image shows wide stripes that repeat every 11 pixels.
//
// Such false detail is called aliasing. A pixel needs an average of the light
// around its center instead.
//
// The filter. The pixel filter says how much the light at each place counts in
// that average. The light at the center counts the most, with a weight of 1.
// The weight falls smoothly to almost 0 at 0.75 pixels to either side:
//
//   weight
//   1 ▲                  ▁▄▆███▆▄▁
//     │                ▂▆█████████▆▂
//     │              ▃▇█████████████▇▃
//     │           ▁▄▇█████████████████▇▄▁
//   0 │     ▁▁▂▃▅▇███████████████████████▇▅▃▂▁▁
//     └┬──────┬──────────────┬──────────────┬──────┬─▶ offset, in pixels
//    −0.75  −0.5             0             0.5   0.75
//              ◀── the pixel's own square ──▶
//
// The filter is 1.5 pixels wide and a pixel is 1 wide, so the averages of
// neighboring pixels overlap and blend. At a quarter of a pixel from the
// center, the weight is 0.52. At the edge of the pixel it is 0.056.
//
// Written as a formula, the pixel's value I is the light L, weighted by the
// filter f around the pixel's center c, over the sum of the weights:
//
//   I = ∫ f(x − c) L(x) dx / ∫ f(x) dx
//
// Here x is a point of the film. Both x and c are in pixels, and f has no unit.
// The sign ∫ is a sum over many small pieces of the film
// (include/umbra/render/backend/sampler/sampler.h). L is a radiance, the light
// that one ray carries (include/umbra/render/frontend/delegate/light.h).
//
// Why this shape. Three kinds of filter compare:
//
// - A box weighs everything inside the pixel by 1 and everything outside by 0.
//   Its sharp edges let through much of the detail that is too fine for the
//   pixels.
// - A sinc is a wave that dies out slowly on both sides. It removes exactly
//   that detail, but it never ends, and some of its weights are negative.
// - A window is a smooth bump that ends. It is a compromise between the two.
//
// umbra's filter is a window, the four-term Blackman-Harris window. It lets
// almost nothing through of a pattern that repeats every 3/8 of a pixel or
// finer: less than a ten-thousandth, where a box lets through up to about a
// tenth. In signal processing, one says that the window's spectrum leaks very
// little beyond its main lobe.
//
// The formula of the window. Along one axis, the window is a sum of cosines.
// Let s say how far across the filter a place lies, from 0 at the left end to 1
// at the right end. The center is s = 1/2. With x the offset from the center
// and W = 1.5 the width, both in pixels:
//
//   s = x / W + 1/2
//   w(s) = a₀ − a₁ cos(2πs) + a₂ cos(4πs) − a₃ cos(6πs)
//
// The coefficients are a₀ = 0.35875, a₁ = 0.48829, a₂ = 0.14128 and
// a₃ = 0.01168. The window is 1 at the center, about 6·10⁻⁵ at its ends, and
// never negative. Its average across the width, ∫₀¹ w(s) ds, is a₀. Each cosine
// goes through whole waves there, so its average is 0.
//
// In two dimensions, the weight is the product of the weights along the two
// axes: f(x, y) = w(x)·w(y), each taken at the s of its offset. A filter that
// splits into such a product is called separable. A quarter of a pixel to the
// right and a quarter up, the weight is 0.52 × 0.52 = 0.27.
//
// Filter importance sampling. There are two ways to give near light more
// weight. One is to spread the samples evenly, and to multiply each by its
// weight. The other is to draw more samples where the weight is larger, and to
// count them all alike. Take a place of weight 1 where the light is 3, and a
// place of weight ½ where it is 6:
//
//   one sample at each, weighted       (1·3 + ½·6) / (1 + ½) = 4
//   two at the first, one at the other (3 + 3 + 6) / 3       = 4
//
// umbra takes the second way, which is called filter importance sampling. Each
// sample belongs to one pixel, and counts for that pixel alone with a weight
// of 1. So a pixel's value is the plain mean of its samples. This lets the
// devices of a render share a pixel. Each renders some of its samples, and the
// films merge knowing only how many samples each one holds
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). The other
// way, called splatting, adds each sample to every pixel within the filter's
// reach.
//
// How thickly the samples fall at a place is their density
// (include/umbra/render/backend/density/density.h). Here the density is the
// filter divided by its sum, p(x) = f(x) / ∫ f. An estimate divides each sample
// by its density (include/umbra/render/backend/sampler/sampler.h). With Xᵢ the
// place of sample i, measured from the center, and N samples, the filter then
// cancels out:
//
//   (1/N) Σᵢ f(Xᵢ) L(Xᵢ) / (p(Xᵢ) ∫ f) = (1/N) Σᵢ L(Xᵢ)
//
// The number of samples at a place cannot be negative, and so neither can the
// filter. Blackman-Harris never is. A filter with some negative weights, such
// as Mitchell-Netravali, cannot be sampled this way.
//
// Drawing one sample. The sampler gives a random number u from 0 to 1, a
// uniform: every value is as likely as any other. It has to become an offset
// that lands near the center more often than far from it. The cumulative
// distribution C does this. C(s) is the share of all samples that land to the
// left of s:
//
//   share, C(s)
//   1 ▲                            ▁▃▄▅▆▆▇▇█████████
//     │                        ▁▃▅▇█████████████████
//     │                     ▂▄▆█████████████████████
//     │                 ▁▃▅▇████████████████████████
//   0 │         ▁▁▂▂▃▄▅▇████████████████████████████
//     └┬──────────┬──────────┬──────────┬──────────┬─▶ s
//      0         ¼          ½          ¾          1
//
// Take u as a share, and find the s where C(s) = u. That s is C⁻¹(u), and the
// offset is x = W (C⁻¹(u) − 1/2). C is steep in the middle, where the weight is
// large. So many values of u lead to places near the center, and few to places
// near the ends:
//
//   u                   0.1    0.25   0.4    0.5   0.6    0.75   0.9
//   offset, in pixels  −0.27  −0.14  −0.05   0     0.05   0.14   0.27
//
// This is inversion (include/umbra/render/backend/density/discrete_choice.h),
// for a choice among all the places across the filter. In formulas, the density
// along one axis, per pixel, is p(x) = w(x/W + 1/2) / (a₀ W) within the filter,
// and 0 beyond. Adding up the window from 0 to s gives
//
//   C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs)
//           − a₃/(6π) sin(6πs)] / a₀
//
// The filter is separable, so each axis is drawn on its own, from its own u.
//
// Solving C(s) = u. No formula gives s from u, so the code comes nearer to it
// step by step, with Newton's method. Stand at some s. C(s) − u says how far
// off the share is. The slope C'(s) says how much the share grows per unit of
// s. Dividing the first by the second says how far to move:
//
//   share
//     ▲                      ╱ a line as steep as C at s
//     │                    ● C(s)
//     │                  ╱ ·
//   u ┼ · · · · · · · ·╱   ·
//     │              ╱ ·   ·
//     └────────────────┴───┴──────▶ s
//                    next  s
//
// Take u = 0.25, and start from s = 0.45. The steps lead to 0.4070, then to
// 0.40395, then to 0.40393, which is the answer to five digits. Close to the
// answer, each step roughly doubles the number of right digits.
//
// Every camera ray solves C(s) = u twice, once per axis. So the code keeps the
// work small:
//
// - It starts close to the answer, from a table of C⁻¹ that the compiler
//   computes. The table holds 257 answers, for u from 0 to 1/2. The code
//   interpolates between the two nearest
//   (include/umbra/base/math/values.h).
// - It computes C and C' cheaply, and precisely even near s = 0, as
//   include/umbra/render/backend/pixel/pixel_filter_cumulative.h explains.
//
// The functions are single-source (include/umbra/base/core/single_source.h),
// and never allocate (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Sources:
// - Fredric J. Harris, "On the Use of Windows for Harmonic Analysis with
//   the Discrete Fourier Transform", Proceedings of the IEEE 66(1), 1978,
//   doi:10.1109/PROC.1978.10837; the four-term Blackman-Harris window and
//   its coefficients.
// - Manfred Ernst, Marc Stamminger and Günther Greiner, "Filter Importance
//   Sampling", IEEE Symposium on Interactive Ray Tracing, 2006,
//   doi:10.1109/RT.2006.280210; samples drawn from the filter, each of
//   weight 1.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/pixel/pixel_filter_cumulative.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::pixel {

// The width W of the filter, in pixels. The filter reaches W/2 on each side
// of a pixel's center. So a sample may land up to a quarter of a pixel
// inside each neighbor, and still counts for its own pixel.
inline constexpr float kPixelFilterWidth = 1.5F;

namespace pixel_filter_internal {

// The number of intervals of the table of InverseCumulative's start, over
// u in [0, 1/2]. Each is 1/512 of u wide. The table holds C⁻¹ at their 257
// ends, the nodes uᵢ = i / 512.
inline constexpr int kStartIntervals = 256;
// The number of terms of the series that the table's roots are solved with, in
// double (include/umbra/render/backend/pixel/pixel_filter_cumulative.h explains
// the series). The first term left out, of s⁶⁵, is under 10⁻³⁰ up to s = 1/2.
inline constexpr std::size_t kStartSeriesTerms = 32;

// The root s of C(s) = `share`, in double: the s that leaves the share `share`
// of the filter's weight to its left. The root lies between `low` and 1/2. The
// function runs Newton's method on C's series (`series`), within the bracket
// [`low`, 1/2]. InverseCumulative says what the bracket is for. A Newton step
// that would leave the bracket goes to its middle instead. The function stops
// on the root itself, once a step moves s by less than 10⁻¹⁵, or after 64
// steps.
constexpr double SeriesInverse(
    const CumulativeSeries<double, kStartSeriesTerms>& series, double share,
    double low) {
  double high = 0.5;
  double across = low;
  for (int iteration = 0; iteration < 64; ++iteration) {
    const CumulativeValue<double> cumulative = SumSeries(series, across);
    const double error = cumulative.value - share;
    if (error == 0.0) {
      break;
    }
    if (error > 0.0) {
      high = across;
    } else {
      low = across;
    }
    const double newton = across - (error / cumulative.slope);
    const double next =
        newton > low && newton < high ? newton : 0.5 * (low + high);
    const double step = next > across ? next - across : across - next;
    across = next;
    if (step < 1e-15) {
      break;
    }
  }
  return across;
}

// The table of InverseCumulative's start: C⁻¹ at the nodes uᵢ = i / 512, for
// i from 0 to 256. The function solves each root in double, from C's series
// of kStartSeriesTerms terms (SeriesInverse), and rounds it once to float.
// Each root starts from the one before, which lies below it.
constexpr std::array<float, kStartIntervals + 1> StartTable() {
  constexpr CumulativeSeries<double, kStartSeriesTerms> kSeries =
      CumulativeSeriesOf<double, kStartSeriesTerms>();
  std::array<float, kStartIntervals + 1> table{};
  int node = 0;
  double root = 0.0;
  for (float& start : table) {
    const double share = static_cast<double>(node) / (2.0 * kStartIntervals);
    root = SeriesInverse(kSeries, share, root);
    start = static_cast<float>(root);
    ++node;
  }
  return table;
}

// The table of InverseCumulative's start (StartTable). The compiler computes
// it, so no device makes it or copies it as it renders. It is 1 KiB. The CPU
// devices read it from the program's constants. A GPU reads it from its
// module's global memory (UMBRA_CONSTANT_TABLE).
UMBRA_CONSTANT_TABLE constexpr std::array<float, kStartIntervals + 1>
    kStartTable = StartTable();
// C⁻¹ rises from 0 to 1/2 across the table, so every start lies within
// the bracket [0, 1] that InverseCumulative starts from.
static_assert(kStartTable.front() == 0.0F && kStartTable.back() == 0.5F);
static_assert(std::ranges::is_sorted(kStartTable));

// Where InverseCumulative starts for `uniform`, at most 1/2. The start is
// interpolated on a straight line between the two nodes of kStartTable around
// u. For example, u = 1/1024 lies halfway between the first two nodes. So it
// starts halfway between C⁻¹(0) = 0 and C⁻¹(1/512) ≈ 0.125.
//
// The start lies within 0.056 of the root in the first interval. There C⁻¹
// rises as the cube root of u, steeply at first, and a straight line follows it
// badly. Beyond that interval, the start lies within 1.7·10⁻³ of the root.
// From there the solver evaluates C 1.7 times on average, and 12 times at
// most, over 2²² uniforms spread evenly across [0, 1).
UMBRA_HOST_DEVICE inline float Start(base::quantity::UniformNumber uniform)
    UMBRA_NONBLOCKING {
  const float position = base::math::Clamp(uniform.Value(), 0.0F, 0.5F) *
                         static_cast<float>(2 * kStartIntervals);
  // The last node ends the last interval, and starts none.
  constexpr int kLastInterval = kStartIntervals - 1;
  const auto below = static_cast<int>(position);
  const int interval = below < kLastInterval ? below : kLastInterval;
  const auto* const node = std::next(kStartTable.begin(), interval);
  return base::math::Lerp(*node, *std::next(node),
                          position - static_cast<float>(interval));
}

// The step length below which InverseCumulative stops: 10⁻⁷ in s, a
// float's resolution near 1.
inline constexpr float kSolverTolerance = 1e-7F;

// The iterate of InverseCumulative after `across`. The root lies in the
// bracket [`low`, `high`], and `across` is now one of its ends. The next
// iterate is the first of these that applies:
//
// 1. The Newton iterate `newton`, when it lies inside the bracket.
// 2. `across` itself, when the Newton step is shorter than
//    kSolverTolerance. The step has converged and rounded onto the
//    bracket's end. Bisection would leave for the bracket's middle, well
//    off the root.
// 3. The bracket's middle.
UMBRA_HOST_DEVICE inline float NextIterate(float across, float newton,
                                           float low,
                                           float high) UMBRA_NONBLOCKING {
  if (newton > low && newton < high) {
    return newton;
  }
  if (std::fabs(newton - across) < kSolverTolerance) {
    return across;
  }
  return 0.5F * (low + high);
}

// The root s of C(s) = `uniform`: the s where C is u, or C⁻¹(u). The uniform is
// at most 1/2. SamplePixelFilter says why.
//
// Newton's method alone may go astray. Near the ends of the filter, C is almost
// flat, so C' is almost 0, and a division by it gives a huge step. For
// u = 0.01, a step from s = 0.05 goes to s = 2.04, past the end of the filter.
// The root is at 0.187. So the function also keeps a bracket: two numbers, low
// and high, with the root between them.
//
// 1. It starts close to the root, from the table of C⁻¹ (Start). The bracket
//    is [0, 1], the whole filter.
// 2. It computes C and C' at s together (Cumulative). C'(s) is w(s) / a₀.
// 3. It moves one end of the bracket to s. C always increases. So if C(s) is
//    above u, the root lies to the left, and s becomes high. Otherwise s
//    becomes low.
// 4. It takes the Newton step, s ← s − (C(s) − u) / C'(s). If that leaves the
//    bracket, it goes to the middle of the bracket instead. This is bisection.
//    It is slower, but it always halves the bracket (NextIterate).
// 5. It repeats steps 2 to 4. It stops on the root itself, once a step moves s
//    by less than kSolverTolerance, or after 32 steps.
UMBRA_HOST_DEVICE inline float InverseCumulative(
    base::quantity::UniformNumber uniform) UMBRA_NONBLOCKING {
  constexpr int kIterations = 32;
  float low = 0.0F;
  float high = 1.0F;
  // Where the sample lies, from 0 to 1 across the filter's width.
  float across = Start(uniform);
  for (int iteration = 0; iteration < kIterations; ++iteration) {
    const CumulativeValue<float> cumulative = Cumulative(across);
    const float error = cumulative.value - uniform.Value();
    // `across` is the root. A Newton step would stay on it, at the
    // bracket's end, and bisection would leave it.
    if (error == 0.0F) {
      break;
    }
    // C increases. So the root lies below `across` when C(across) > u, and
    // above it otherwise.
    if (error > 0.0F) {
      high = across;
    } else {
      low = across;
    }
    // The Newton step along C'. Where the slope vanishes, the step is
    // infinite. It leaves every bracket, and NextIterate bisects.
    const float newton = cumulative.slope > 0.0F
                             ? across - (error / cumulative.slope)
                             : std::numeric_limits<float>::infinity();
    const float next = NextIterate(across, newton, low, high);
    const float step = std::fabs(next - across);
    across = next;
    if (step < kSolverTolerance) {
      break;
    }
  }
  return across;
}

}  // namespace pixel_filter_internal

// The offset along one axis of a sample whose uniform number is `uniform`.
// The offset is in pixels from the center, from −0.75 to 0.75. A share u of
// all samples lands to the left of it: x = W (C⁻¹(u) − 1/2). So the samples
// fall with the density p(x) of the file's description.
//
// The function solves C⁻¹ only for uniforms up to 1/2. The filter is the same
// on both sides of its center, so C(1 − s) = 1 − C(s). A uniform above 1/2
// gives the offset of 1 − u, with its sign turned. For example, 0.9 gives 0.27,
// because 0.1 gives −0.27.
//
// Rounding is the reason. A float tells numbers near 0 apart far more finely
// than numbers near 1. Near u = 1, C would round as coarsely as the uniforms
// themselves. C is almost flat there, so a small error in C moves the root a
// long way. A larger uniform could then land to the left of a smaller one.
// Near u = 0, C is fine enough, and float computes 1 − u exactly.
//
// The offset lies within 1.2·10⁻⁷ pixels of the exact root. A larger
// uniform's offset lies at most 1.2·10⁻⁷ pixels left of a smaller one's.
// Both bounds are measured over every float of [0, 1/2], with and without
// FMA contraction. The exact root is C⁻¹ in long double, from the same
// float coefficients.
UMBRA_HOST_DEVICE [[nodiscard]] inline float SamplePixelFilter(
    base::quantity::UniformNumber uniform) UMBRA_NONBLOCKING {
  using pixel_filter_internal::InverseCumulative;
  // Whether the offset lies right of the center, mirrored from the lower
  // half. 1 − u is exact in float there, where u ≥ 1/2, and lies in (0, 1/2).
  const bool mirrored = uniform.Value() > 0.5F;
  const base::quantity::UniformNumber lower =
      mirrored ? base::quantity::UniformNumber(1.0F - uniform.Value())
               : uniform;
  // From s in [0, 1/2] to the offset in pixels from the center, left of it.
  const float offset = (InverseCumulative(lower) - 0.5F) * kPixelFilterWidth;
  UMBRA_ENSURES(std::fabs(offset) <= 0.5F * kPixelFilterWidth,
                "the root is solved within a bracket, the filter's width");
  return mirrored ? -offset : offset;
}

// The offset from a pixel's center, in raster space, of a sample whose
// uniforms are `uniform`. The filter is separable, so each axis is drawn on
// its own, from its own uniform.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Vector2f<base::math::Raster>
SamplePixelFilter(const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  return {SamplePixelFilter(base::math::UniformX(uniform)),
          SamplePixelFilter(base::math::UniformY(uniform))};
}

}  // namespace umbra::render::backend::pixel

UMBRA_ASSUME_NONNULL_END
