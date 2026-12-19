// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter: where in a pixel each camera sample lands. Every device
// samples its camera rays with it. A pixel's value is then the image
// filtered by a Blackman-Harris window, not by a box. These functions are
// single-source, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Reconstruction. A pixel's value is a weighted average of the light around
// the pixel's center. The radiance L that reaches the film is a continuous
// image. Radiance is the flux a ray carries per unit projected area and
// solid angle, in W/(m²·sr) (include/umbra/render/frontend/delegate/light.h). A
// pixel holds one value of that image. Taking L at the pixel's center alone
// aliases. Detail finer than the pixel grid comes back as false patterns and
// jagged edges. So the pixel's value I averages L around the center c, weighted
// by the filter f:
//
//   I = ∫ f(x − c) L(x) dx / ∫ f(x) dx
//
// Here x is a point of the film, and x and c are in pixels. The filter f is
// unitless, and falls to 0 a little way from the center. Three filters
// compare:
//
// - A box filter is 1 inside the pixel and 0 outside. It keeps much of the
//   detail that the grid cannot hold.
// - The sinc is the ideal low-pass filter. It is infinitely wide, and has
//   negative lobes.
// - A window is a smooth bump of finite width. It is a compromise between
//   the two.
//
// umbra's filter is the four-term Blackman-Harris window. Its spectrum leaks
// very little beyond its main lobe. It is 1.5 pixels wide, so the footprints
// of neighboring pixels overlap and blend.
//
// The filter is separable: f(x, y) = w(x)·w(y). Along one axis, w is a sum
// of cosines of s, the position across the width from 0 to 1:
//
//   w(s) = a₀ − a₁ cos(2πs) + a₂ cos(4πs) − a₃ cos(6πs)
//   s = x / W + 1/2 ∈ [0, 1]
//
// Here x is the offset from the center, in pixels, and W = 1.5 pixels is
// the width. The coefficients are a₀ = 0.35875, a₁ = 0.48829,
// a₂ = 0.14128 and a₃ = 0.01168. The window is 1 at the center (s = 1/2).
// It is about 6·10⁻⁵ at its edges, and never negative. Its integral
// ∫₀¹ w(s) ds is a₀, because every cosine integrates to 0 over whole
// periods.
//
// Filter importance sampling. Each sample counts for its own pixel alone,
// with a weight of 1. Splatting would instead weight each sample into every
// pixel within the filter's reach. Here each sample's offset from its
// pixel's center is drawn with a density proportional to the filter. That
// density is the filter normalized, p(x) = f(x) / ∫ f. The Monte Carlo
// estimator of I (include/umbra/render/backend/sampler/sampler.h) then
// simplifies:
//
//   (1/N) Σᵢ f(Xᵢ) L(Xᵢ) / (p(Xᵢ) ∫ f) = (1/N) Σᵢ L(Xᵢ)
//
// So a pixel's value is the plain mean of its samples. Devices render the
// passes of a pixel's samples independently. Their films merge with the
// passes' counts as the only weights
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// A weight of 1 needs p ≥ 0, so the filter must be non-negative.
// Blackman-Harris is. A filter with negative lobes, such as
// Mitchell-Netravali, cannot be sampled this way.
//
// Inversion. Along one axis, the density per pixel is
// p(x) = w(x/W + 1/2) / (a₀ W) for |x| ≤ W/2, and 0 beyond. Its cumulative
// distribution C, in terms of s, rises from C(0) = 0 to C(1) = 1:
//
//   C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs)
//           − a₃/(6π) sin(6πs)] / a₀
//
// A uniform u in [0, 1) maps to the offset x = W (C⁻¹(u) − 1/2). That offset
// is distributed with p. For example, u = 1/2 gives s = 1/2, and the offset
// 0 at the pixel's center. C has no closed-form inverse, so
// SamplePixelFilter solves C(s) = u numerically.
//
// Near s = 0, the terms of C's closed form cancel to a value thousands of
// times smaller than themselves. Float would round that value to a few
// digits. So there C comes from its Taylor series about 0 instead. The roots
// of neighboring uniforms then stay in order.
// include/umbra/render/backend/pixel/pixel_filter_cumulative.h computes C,
// and states its error.
//
// Every camera ray solves C(s) = u twice, once per axis, so the solver is
// kept cheap:
//
// - It starts close to the root, from a table of C⁻¹ that the compiler
//   computes. The table holds 257 roots over u in [0, 1/2], and the solver
//   interpolates linearly between them.
// - Each of its Newton steps needs C and its slope C'. From s = 1/4, both
//   come from one sine and one cosine of 2πs, by the multiple-angle
//   identities. Below, both come from series, with no sine or cosine.
//
// The filter is separable, so each axis is sampled on its own, from its own
// uniform.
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
// The number of terms of the series in double that the table's roots
// solve. The first term left out, of s⁶⁵, is under 10⁻³⁰ up to s = 1/2.
inline constexpr std::size_t kStartSeriesTerms = 32;

// The root s of C(s) = `uniform`, in double, at most 1/2. The root lies
// at or above `low`. The function runs Newton's method on C's series
// (`series`), within the bracket [`low`, 1/2]. A step that would leave
// the bracket bisects it instead. The function stops on the root itself,
// once a step moves s by less than 10⁻¹⁵, or after 64 steps.
constexpr double SeriesInverse(
    const CumulativeSeries<double, kStartSeriesTerms>& series, double uniform,
    double low) {
  double high = 0.5;
  double across = low;
  for (int iteration = 0; iteration < 64; ++iteration) {
    const CumulativeValue<double> cumulative = SumSeries(series, across);
    const double error = cumulative.value - uniform;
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
    const double uniform = static_cast<double>(node) / (2.0 * kStartIntervals);
    root = SeriesInverse(kSeries, uniform, root);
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

// Where InverseCumulative starts for `uniform`, at most 1/2: C⁻¹(u) linear
// between the two nodes of kStartTable around u. For example, u = 1/1024
// starts halfway between C⁻¹(0) = 0 and C⁻¹(1/512) ≈ 0.125.
//
// The start lies within 0.056 of the root in the first interval, where C⁻¹
// rises as the cube root of u. Beyond it, the start lies within 1.7·10⁻³.
// From there the solver evaluates C 1.7 times on average, and 12 times at
// most, over 2²² uniforms spread evenly across [0, 1).
UMBRA_HOST_DEVICE inline float Start(float uniform) UMBRA_NONBLOCKING {
  const float position = base::math::Clamp(uniform, 0.0F, 0.5F) *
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

// The root s of C(s) = `uniform`: C⁻¹(u). The uniform is at most 1/2,
// where C is close to 0 and resolved finely.
//
// The function runs Newton's method kept within a bracket:
//
// 1. It starts close to the root, from the table of C⁻¹ (Start).
// 2. Each Newton step is s ← s − (C(s) − u) / C'(s), with
//    C'(s) = w(s) / a₀. Cumulative gives C and C' together. The steps
//    converge quadratically near the root.
// 3. The bracket [low, high] always holds the root, since C increases. It
//    starts as [0, 1], and shrinks at every step.
// 4. A Newton step that would leave the bracket becomes bisection
//    (NextIterate). Bisection keeps the iteration safe near the edges. There
//    w is close to 0, and a Newton step would overshoot.
//
// The function stops on the root itself, once a step moves s by less than
// kSolverTolerance, or after 32 steps.
UMBRA_HOST_DEVICE inline float InverseCumulative(float uniform)
    UMBRA_NONBLOCKING {
  constexpr int kIterations = 32;
  float low = 0.0F;
  float high = 1.0F;
  // Where the sample lies, from 0 to 1 across the filter's width.
  float across = Start(uniform);
  for (int iteration = 0; iteration < kIterations; ++iteration) {
    const CumulativeValue<float> cumulative = Cumulative(across);
    const float error = cumulative.value - uniform;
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

// The offset along one axis, in pixels, within the filter's width, for a
// uniform `uniform` from 0 to 1. A fraction u of the distribution lies below
// the offset. The offset inverts the cumulative distribution:
// x = W (C⁻¹(u) − 1/2). So the offset is distributed with the density p(x)
// above.
//
// The window is symmetric about its center, so C(1 − s) = 1 − C(s). A
// uniform above 1/2 gives the mirror of the offset of 1 − u. Float
// subtracts 1 − u exactly there. So the function solves C⁻¹ only where C is
// close to 0. Near 1, C rounds to ulps of 1, as coarse as the uniforms
// themselves. Where the window is flat, the root would move by several of
// those ulps. Neighboring uniforms could then land out of order.
//
// The offset lies within 1.2·10⁻⁷ pixels of the exact root. A larger
// uniform's offset lies at most 1.2·10⁻⁷ pixels left of a smaller one's.
// Both bounds are measured over every float of [0, 1/2], with and without
// FMA contraction. The exact root is C⁻¹ in long double, from the same
// float coefficients.
UMBRA_HOST_DEVICE [[nodiscard]] inline float SamplePixelFilter(float uniform)
    UMBRA_NONBLOCKING {
  using pixel_filter_internal::InverseCumulative;
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "a uniform number is a fraction of the distribution");
  // Whether the offset lies right of the center, mirrored from the lower
  // half. 1 − u is exact in float there, where u ≥ 1/2.
  const bool mirrored = uniform > 0.5F;
  const float lower = mirrored ? 1.0F - uniform : uniform;
  // From s in [0, 1/2] to the offset in pixels from the center, left of it.
  const float offset = (InverseCumulative(lower) - 0.5F) * kPixelFilterWidth;
  UMBRA_ENSURES(std::fabs(offset) <= 0.5F * kPixelFilterWidth,
                "the root is solved within a bracket, the filter's width");
  return mirrored ? -offset : offset;
}

// The offset from a pixel's center, in raster space, of a sample whose
// uniforms are `uniform`. The filter is separable, so each axis is sampled
// on its own.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Vector2f<base::math::Raster>
SamplePixelFilter(const base::math::Point2f<base::math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  return {SamplePixelFilter(uniform.x()), SamplePixelFilter(uniform.y())};
}

}  // namespace umbra::render::backend::pixel

UMBRA_ASSUME_NONNULL_END
