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
#include <limits>
#include <numbers>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::pixel {

// The width W of the filter, in pixels. The filter reaches W/2 on each side
// of a pixel's center. So a sample may land up to a quarter of a pixel
// inside each neighbor, and still counts for its own pixel.
inline constexpr float kPixelFilterWidth = 1.5F;

namespace pixel_filter_internal {

// The coefficients a₀ to a₃ of the four-term Blackman-Harris window. They
// sum to 1, the window's value at its center. a₀ is also the window's
// integral over its width, s from 0 to 1.
inline constexpr float kA0 = 0.35875F;
// See kA0.
inline constexpr float kA1 = 0.48829F;
// See kA0.
inline constexpr float kA2 = 0.14128F;
// See kA0.
inline constexpr float kA3 = 0.01168F;
// 2π. The window's cosines have periods of 1, 1/2 and 1/3 in s.
inline constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

// The window w(s) at s = `across`, which runs from 0 to 1 across the width.
// The window is 1 at its center and about 6·10⁻⁵ at either edge. Unitless.
UMBRA_HOST_DEVICE inline float Window(float across) UMBRA_NONBLOCKING {
  return kA0 -
         (kA1 *
          base::math::Cos(base::quantity::Radians<float>(kTwoPi * across))) +
         (kA2 * base::math::Cos(
                    base::quantity::Radians<float>(2.0F * kTwoPi * across))) -
         (kA3 * base::math::Cos(
                    base::quantity::Radians<float>(3.0F * kTwoPi * across)));
}

// Where Cumulative hands over from its series about s = 0 to the closed
// form. That is s = 1/4, an offset of 3/8 of a pixel left of the center.
inline constexpr float kSeriesEnd = 0.25F;
// The number of terms of that series, d₀ to d₁₁. The first term left out,
// of s²⁵, is at most 2.2·10⁻¹⁰ of C below s = 1/4. That is far under
// float's rounding.
inline constexpr int kSeriesTerms = 12;

// The coefficients dₖ of C's Taylor series about s = 0, from the window's
// coefficients. The series is C(s) = Σₖ dₖ s²ᵏ⁺¹. The coefficients come
// highest first, d₁₁ to d₀, the order Horner's rule takes them in.
//
// Each cosine has the series cos(x) = Σₖ (−1)ᵏ x²ᵏ / (2k)!. Put x = 2πms
// for the term of period 1/m. Then w(s) = Σₖ cₖ s²ᵏ, with
//
//   c₀ = a₀ − a₁ + a₂ − a₃ = w(0)
//   cₖ = (−1)ᵏ (2π)²ᵏ / (2k)! · (−a₁ + 4ᵏ a₂ − 9ᵏ a₃)   for k ≥ 1
//
// Integrating term by term from 0, and dividing by a₀, gives
// dₖ = cₖ / ((2k + 1) a₀).
//
// The function computes the coefficients in double, from the float
// coefficients of the closed form, and rounds each once. So w(0) ≈ 6·10⁻⁵
// does not keep the rounding of the four coefficients that cancel to it.
constexpr std::array<float, kSeriesTerms> CumulativeSeries() {
  const auto a_0 = static_cast<double>(kA0);
  const auto a_1 = static_cast<double>(kA1);
  const auto a_2 = static_cast<double>(kA2);
  const auto a_3 = static_cast<double>(kA3);
  const double two_pi_squared = 4.0 * std::numbers::pi * std::numbers::pi;
  // The k of the coefficient being filled. Then the factors of its cₖ:
  // (−1)ᵏ (2π)²ᵏ / (2k)!, 4ᵏ and 9ᵏ.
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

// The fraction C(s) of the window's integral from 0 to s = `across`. C is
// the filter's cumulative distribution along one axis. It rises from 0 at
// s = 0 to 1 at s = 1. C always increases, since its derivative w(s) / a₀
// is positive.
//
// The closed form is a sum of terms of about 0.1:
//
//   C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs)
//           − a₃/(6π) sin(6πs)] / a₀
//
// Near s = 0, those terms cancel to a value thousands of times smaller. C
// grows there only as fast as the window, from w(0) ≈ 6·10⁻⁵. The sum keeps
// the terms' absolute rounding, a few times 10⁻⁸. So the sum loses C's
// relative precision where C is small. The root of C(s) = u then moves by
// a₀/w(s) times that rounding. That is up to 1.5·10⁻⁵ of a pixel, enough to
// put neighboring uniforms out of order.
//
// So below s = 1/4, C is the Taylor series of CumulativeSeries instead. The
// function sums the series by Horner's rule in s². The magnitudes of its
// terms sum to less than 1.2 times C, so the terms hardly cancel. Measured
// over every float below 1/4, the series lies within 3.2·10⁻⁷ of C. Its
// truncation lies within 2.2·10⁻¹⁰.
//
// From s = 1/4, where C ≈ 0.035, the closed form lies within 1.1·10⁻⁶ of C.
// The error shrinks as C grows. It moves the root by about 10⁻⁷ of a pixel
// at most. The two forms differ by no more at the handover.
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
      (kA1 / kTwoPi *
       base::math::Sin(base::quantity::Radians<float>(kTwoPi * across))) +
      (kA2 / (2.0F * kTwoPi) *
       base::math::Sin(
           base::quantity::Radians<float>(2.0F * kTwoPi * across))) -
      (kA3 / (3.0F * kTwoPi) *
       base::math::Sin(base::quantity::Radians<float>(3.0F * kTwoPi * across)));
  return integral / kA0;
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
// 1. It starts from s₀ = u.
// 2. Each Newton step is s ← s − (C(s) − u) / C'(s), with
//    C'(s) = w(s) / a₀. The steps converge quadratically near the root.
// 3. The bracket [low, high] always holds the root, since C increases. The
//    bracket shrinks at every step.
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
  float across = base::math::Clamp(uniform, 0.0F, 1.0F);
  for (int iteration = 0; iteration < kIterations; ++iteration) {
    const float error = Cumulative(across) - uniform;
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
    // The Newton step along C'(s) = w(s) / a₀. Where the slope vanishes,
    // the step is infinite. It leaves every bracket, and NextIterate bisects.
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
