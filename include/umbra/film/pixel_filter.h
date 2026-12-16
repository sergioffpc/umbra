// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter every device samples its camera rays with: where in a
// pixel each sample lands, so that the pixel's value is the image filtered
// by a Blackman-Harris window rather than a box. These functions are
// single-source, and never allocate
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Reconstruction. The radiance L reaching the film (the flux a ray carries per
// unit projected area and solid angle, in W/(m²·sr); see src/delegate/light.h)
// is a continuous image; a pixel is one value of it. Taking L at the pixel's
// center alone aliases: detail finer than the pixel grid comes back as false
// patterns and jagged edges. A pixel's value is instead a weighted average of L
// around its center,
//
//   I = ∫ f(x − c) L(x) dx / ∫ f(x) dx
//
// with x a point of the film and c the pixel's center, both in pixels, and
// f the filter, unitless, which falls to 0 a little way from the center.
// A box filter, 1 inside the pixel and 0 outside, keeps much of the detail
// the grid cannot hold; the ideal low-pass filter, the sinc, is infinitely
// wide and has negative lobes. A window, a smooth bump of finite width,
// is a compromise between the two: umbra's is the four-term
// Blackman-Harris window, whose spectrum leaks very little beyond its main
// lobe, 1.5 pixels wide so that the footprints of neighboring pixels
// overlap and blend.
//
// The filter is separable, f(x, y) = w(x)·w(y), with, along one axis,
//
//   w(s) = a₀ − a₁ cos(2πs) + a₂ cos(4πs) − a₃ cos(6πs),
//   s = x / W + 1/2 ∈ [0, 1]
//
// where x is the offset from the center, in pixels, W = 1.5 pixels the
// width, and a₀ = 0.35875, a₁ = 0.48829, a₂ = 0.14128, a₃ = 0.01168. It is
// 1 at the center (s = 1/2), about 6·10⁻⁵ at its edges, never negative, and
// integrates to ∫₀¹ w(s) ds = a₀ since every cosine integrates to 0 over
// whole periods.
//
// Filter importance sampling. Rather than weighting each sample into every
// pixel within the filter's reach (splatting), each sample's offset from
// its pixel's center is drawn with a density proportional to the filter,
// p(x) = f(x) / ∫ f, the filter normalized. The Monte Carlo estimator of I
// (see include/umbra/sampling/sampler.h) is then (1/N) Σᵢ f(Xᵢ) L(Xᵢ) /
// (p(Xᵢ) ∫ f) = (1/N) Σᵢ L(Xᵢ): every sample weighs 1, and counts for its
// own pixel alone. A pixel's value is the plain mean of its samples, so
// devices render the passes of a pixel's samples independently and their
// films merge with the passes' counts as the only weights
// (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md).
// A sample weight of 1 requires p ≥ 0, so the filter must be non-negative,
// which Blackman-Harris is; a filter with negative lobes, such as
// Mitchell-Netravali, could not be sampled this way.
//
// Along one axis, the density, per pixel, is p(x) = w(x/W + 1/2) / (a₀ W)
// for |x| ≤ W/2 and 0 beyond, and its cumulative distribution, in terms of
// s, is
//
//   C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs)
//           − a₃/(6π) sin(6πs)] / a₀,
//
// from C(0) = 0 to C(1) = 1. A uniform u in [0, 1) maps to the offset
// x = W (C⁻¹(u) − 1/2), which is distributed with p (inversion). C has no
// closed-form inverse, so SamplePixelFilter solves C(s) = u numerically.
// Near s = 0 the terms of C's closed form cancel to a value thousands of
// times smaller than themselves, which float would round to a few digits;
// there C is computed from its Taylor series about 0 instead, so that the
// roots of neighboring uniforms stay in order.
// By separability, the two axes are sampled apart from two uniforms.
//
// Sources:
// - Fredric J. Harris, "On the Use of Windows for Harmonic Analysis with
//   the Discrete Fourier Transform", Proceedings of the IEEE 66(1), 1978,
//   doi:10.1109/PROC.1978.10837; the four-term Blackman-Harris window and
//   its coefficients.
// - Manfred Ernst, Marc Stamminger and Günther Greiner, "Filter Importance
//   Sampling", IEEE Symposium on Interactive Ray Tracing, 2006,
//   doi:10.1109/RT.2006.280210; drawing samples from the filter, each of
//   weight 1, rather than weighting them.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/math/plane.h"
#include "umbra/math/scalar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/trigonometry.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::film {

// The width W of the filter, in pixels: it reaches W/2 on each side of a
// pixel's center, so that a sample may land up to a quarter of a pixel
// inside each neighbor, and still counts for its own pixel.
inline constexpr float kPixelFilterWidth = 1.5F;

namespace pixel_filter_internal {

// The coefficients a₀ to a₃ of the four-term Blackman-Harris window, which
// sum to 1, its value at its center. a₀ is also its integral over its
// width, s from 0 to 1.
inline constexpr float kA0 = 0.35875F;
// See kA0.
inline constexpr float kA1 = 0.48829F;
// See kA0.
inline constexpr float kA2 = 0.14128F;
// See kA0.
inline constexpr float kA3 = 0.01168F;
// 2π: the window's cosines have periods of 1, 1/2 and 1/3 in s.
inline constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

// The window w(s) at s = `across`, from 0 to 1 across its width: 1 at its
// center, about 6·10⁻⁵ at either edge. Unitless.
UMBRA_HOST_DEVICE inline float Window(float across) UMBRA_NONBLOCKING {
  return kA0 - (kA1 * math::Cos(core::Radians<float>(kTwoPi * across))) +
         (kA2 * math::Cos(core::Radians<float>(2.0F * kTwoPi * across))) -
         (kA3 * math::Cos(core::Radians<float>(3.0F * kTwoPi * across)));
}

// Where Cumulative hands over from its series about s = 0 to the closed
// form: s = 1/4, an offset of 3/8 of a pixel left of the center.
inline constexpr float kSeriesEnd = 0.25F;
// The number of terms of that series, d₀ to d₁₁: the first left out, of
// s²⁵, is at most 2.2·10⁻¹⁰ of C below s = 1/4, far under float's
// rounding.
inline constexpr int kSeriesTerms = 12;

// The coefficients of C(s) = Σₖ dₖ s²ᵏ⁺¹, C's Taylor series about s = 0,
// from the window's, highest first, d₁₁ to d₀, the order Horner's rule
// takes them in. Each cosine's series, cos(x) = Σₖ (−1)ᵏ x²ᵏ / (2k)!, at
// x = 2πms for the term of period 1/m, gives w(s) = Σₖ cₖ s²ᵏ with
//
//   c₀ = a₀ − a₁ + a₂ − a₃ = w(0),
//   cₖ = (−1)ᵏ (2π)²ᵏ / (2k)! · (−a₁ + 4ᵏ a₂ − 9ᵏ a₃)   for k ≥ 1,
//
// and integrating term by term from 0, and dividing by a₀, dₖ = cₖ /
// ((2k + 1) a₀). They are computed in double, from the float coefficients
// the closed form uses, and rounded once, so that w(0) ≈ 6·10⁻⁵ does not
// keep the rounding of the four coefficients that cancel to it.
constexpr std::array<float, kSeriesTerms> CumulativeSeries() {
  const auto a_0 = static_cast<double>(kA0);
  const auto a_1 = static_cast<double>(kA1);
  const auto a_2 = static_cast<double>(kA2);
  const auto a_3 = static_cast<double>(kA3);
  const double two_pi_squared = 4.0 * std::numbers::pi * std::numbers::pi;
  // The k of the coefficient being filled, and (−1)ᵏ (2π)²ᵏ / (2k)!, 4ᵏ
  // and 9ᵏ, the factors of its cₖ.
  int order = 0;
  double factor = 1.0;
  double four_power = 1.0;
  double nine_power = 1.0;
  std::array<float, kSeriesTerms> series{};
  for (float& coefficient : series) {
    // At k = 0 the factors are all 1, and cₖ is c₀.
    const double window_coefficient =
        (order == 0 ? a_0 : 0.0) +
        (factor * (-a_1 + (four_power * a_2) - (nine_power * a_3)));
    coefficient =
        static_cast<float>(window_coefficient / (((2.0 * order) + 1.0) * a_0));
    ++order;
    factor *= -two_pi_squared / (((2.0 * order) - 1.0) * (2.0 * order));
    four_power *= 4.0;
    nine_power *= 9.0;
  }
  std::ranges::reverse(series);
  return series;
}

// The fraction C(s) of the window's integral from 0 to s = `across`: the
// cumulative distribution of the filter along one axis, from 0 at s = 0 to
// 1 at s = 1, increasing, since its derivative w(s) / a₀ is positive.
//
// The closed form C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs) −
// a₃/(6π) sin(6πs)] / a₀ is a sum of terms of about 0.1 that, near s = 0,
// cancel to a value thousands of times smaller: C grows there only as the
// window does, from w(0) ≈ 6·10⁻⁵. The sum keeps the terms' absolute
// rounding, a few times 10⁻⁸, so it loses C's relative precision where C
// is small, and the root of C(s) = u moves by a₀/w(s) times that: up to
// 1.5·10⁻⁵ of a pixel, enough that neighboring uniforms land out of order.
// Below s = 1/4, C is instead the Taylor series of
// CumulativeSeries, by Horner's rule in s², whose terms' magnitudes sum to
// less than 1.2 times C, so that they hardly cancel: measured over every
// float below 1/4, it is within 3.2·10⁻⁷ of C, its truncation within
// 2.2·10⁻¹⁰. From s = 1/4, where C ≈ 0.035, the closed form is within
// 1.1·10⁻⁶ of C, less as C grows, which moves the root by about 10⁻⁷ of
// a pixel at most, and the two forms differ by no more at the handover.
UMBRA_HOST_DEVICE inline float Cumulative(float across) UMBRA_NONBLOCKING {
  if (across < kSeriesEnd) {
    constexpr std::array<float, kSeriesTerms> kSeries = CumulativeSeries();
    const float square = across * across;
    float sum = 0.0F;
    for (const float coefficient : kSeries) {
      sum = (sum * square) + coefficient;
    }
    return across * sum;
  }
  const float integral =
      (kA0 * across) -
      (kA1 / kTwoPi * math::Sin(core::Radians<float>(kTwoPi * across))) +
      (kA2 / (2.0F * kTwoPi) *
       math::Sin(core::Radians<float>(2.0F * kTwoPi * across))) -
      (kA3 / (3.0F * kTwoPi) *
       math::Sin(core::Radians<float>(3.0F * kTwoPi * across)));
  return integral / kA0;
}

// How short a step of InverseCumulative ends it: 10⁻⁷ in s, a float's
// resolution near 1.
inline constexpr float kSolverTolerance = 1e-7F;

// The iterate of InverseCumulative after `across`, where the root lies in
// the bracket [`low`, `high`], one of whose ends `across` now is: the
// Newton iterate `newton` where it lies inside the bracket; else, where
// the Newton step is shorter than kSolverTolerance, `across` itself, the
// step having converged and rounded onto the bracket's end, which
// bisection would leave for the bracket's middle, well off the root; else
// the bracket's middle.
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

// The root s of C(s) = `uniform`, for a uniform of at most 1/2, where C is
// close to 0 and resolved finely: C⁻¹(u).
//
// It is solved by Newton's method kept within a bracket: from s₀ = u, each
// step s ← s − (C(s) − u) / C'(s), with C'(s) = w(s) / a₀, converges
// quadratically near the root; the bracket [low, high], which always holds
// the root since C increases, shrinks at every step, and a Newton step that
// would leave it is replaced by bisection (NextIterate). That keeps the
// iteration safe near the edges, where w is close to 0 and a Newton step
// would overshoot. It stops on the root itself, once a step moves s by less
// than kSolverTolerance, or after 32 steps.
UMBRA_HOST_DEVICE inline float InverseCumulative(float uniform)
    UMBRA_NONBLOCKING {
  constexpr int kIterations = 32;
  float low = 0.0F;
  float high = 1.0F;
  // Where the sample lies, from 0 to 1 across the filter's width.
  float across = math::Clamp(uniform, 0.0F, 1.0F);
  for (int iteration = 0; iteration < kIterations; ++iteration) {
    const float error = Cumulative(across) - uniform;
    // `across` is the root: a Newton step would stay on it, at the bracket's
    // end, and bisection would leave it.
    if (error == 0.0F) {
      break;
    }
    // C increases: the root lies below `across` when C(across) > u, above
    // it otherwise.
    if (error > 0.0F) {
      high = across;
    } else {
      low = across;
    }
    // The Newton step along C'(s) = w(s) / a₀; where the slope vanishes, an
    // infinite one, which leaves every bracket, for NextIterate to bisect.
    const float slope = Window(across) / kA0;
    const float newton = slope > 0.0F ? across - (error / slope)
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

// The offset along one axis, in pixels, within the filter's width, at which
// a fraction `uniform`, from 0 to 1, of the distribution lies below: the
// inverse of its cumulative distribution, x = W (C⁻¹(u) − 1/2). An offset
// so drawn is distributed with the density p(x) above.
//
// The window is symmetric about its center, so C(1 − s) = 1 − C(s), and a
// uniform above 1/2 gives the mirror of the offset of 1 − u, which float
// subtracts exactly there. C⁻¹ is solved only where C is close to 0: near
// 1, C rounds to ulps of 1, as coarse as the uniforms themselves, and where
// the window is flat its root would move by several of them, so that
// neighboring uniforms could land out of order.
UMBRA_HOST_DEVICE [[nodiscard]] inline float SamplePixelFilter(float uniform)
    UMBRA_NONBLOCKING {
  using pixel_filter_internal::InverseCumulative;
  UMBRA_EXPECTS(math::IsWithinUnit(uniform),
                "a uniform number is a fraction of the distribution");
  // Whether the offset lies right of the center, mirrored from the lower
  // half; 1 − u is exact in float there, where u ≥ 1/2.
  const bool mirrored = uniform > 0.5F;
  const float lower = mirrored ? 1.0F - uniform : uniform;
  // From s in [0, 1/2] to the offset in pixels from the center, left of it.
  const float offset = (InverseCumulative(lower) - 0.5F) * kPixelFilterWidth;
  UMBRA_ENSURES(std::fabs(offset) <= 0.5F * kPixelFilterWidth,
                "the root is solved within a bracket, the filter's width");
  return mirrored ? -offset : offset;
}

// The offset from a pixel's center, in raster space, of a sample whose
// uniforms are `uniform`: each axis sampled apart, the filter being
// separable.
UMBRA_HOST_DEVICE [[nodiscard]] inline math::Vector2f<math::Raster>
SamplePixelFilter(const math::Point2f<math::UnitSquare>& uniform)
    UMBRA_NONBLOCKING {
  return {SamplePixelFilter(uniform.x()), SamplePixelFilter(uniform.y())};
}

}  // namespace umbra::film

UMBRA_ASSUME_NONNULL_END
