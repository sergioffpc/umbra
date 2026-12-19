// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter's cumulative distribution C along one axis, and its slope
// C'. The solver of include/umbra/render/backend/pixel/pixel_filter.h takes
// both at each of its Newton steps, and that file holds the theory: the
// Blackman-Harris window w, and why the filter is sampled by C⁻¹. Here s
// runs from 0 to 1 across the filter's width, and C' = w / a₀. This file
// computes C and C' as cheaply as float allows, within the bounds it states.
// The code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// C has a closed form, a sum of three sines of s, and w a sum of three
// cosines. Near s = 0, the closed form's terms cancel, and float loses C's
// relative precision. So C has two forms:
//
// - below s = 1/4, a Taylor series about 0, whose terms hardly cancel;
// - from s = 1/4, the closed form, from one sine and one cosine of 2πs.
//
// The multiple-angle identities give the harmonics of 4πs and 6πs from those
// of 2πs. A Newton step then calls the math library twice, not six times.
//
// Source:
// - Fredric J. Harris, "On the Use of Windows for Harmonic Analysis with
//   the Discrete Fourier Transform", Proceedings of the IEEE 66(1), 1978,
//   doi:10.1109/PROC.1978.10837; the four-term Blackman-Harris window and
//   its coefficients.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <numbers>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::pixel::pixel_filter_internal {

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

// The cosines and sines of the window's three harmonics at one s: of 2πs,
// 4πs and 6πs. The window w sums the cosines, and the cumulative C sums the
// sines. Each lies within [−1, 1].
struct Harmonics {
  // cos(2πs).
  float cos_1 = 0.0F;
  // sin(2πs).
  float sin_1 = 0.0F;
  // cos(4πs).
  float cos_2 = 0.0F;
  // sin(4πs).
  float sin_2 = 0.0F;
  // cos(6πs).
  float cos_3 = 0.0F;
  // sin(6πs).
  float sin_3 = 0.0F;
};

// The harmonics at s = `across`, from one sine and one cosine of 2πs. The
// multiple-angle identities give the other four, with x = 2πs:
//
//   cos 2x = 2 cos²x − 1          sin 2x = 2 sin x cos x
//   cos 3x = cos x (2 cos 2x − 1)  sin 3x = sin x (2 cos 2x + 1)
//
// An identity costs a few multiplications, where a sine or a cosine costs a
// call into the math library. For example, at s = 1/8, cos x and sin x are
// both √2/2. So cos 2x = 0, sin 2x = 1, cos 3x = −√2/2 and sin 3x = √2/2.
UMBRA_HOST_DEVICE inline Harmonics HarmonicsAt(float across) UMBRA_NONBLOCKING {
  const base::quantity::Radians<float> angle(kTwoPi * across);
  const float cos_1 = base::math::Cos(angle);
  const float sin_1 = base::math::Sin(angle);
  const float cos_2 = (2.0F * cos_1 * cos_1) - 1.0F;
  return {
      .cos_1 = cos_1,
      .sin_1 = sin_1,
      .cos_2 = cos_2,
      .sin_2 = 2.0F * sin_1 * cos_1,
      .cos_3 = cos_1 * ((2.0F * cos_2) - 1.0F),
      .sin_3 = sin_1 * ((2.0F * cos_2) + 1.0F),
  };
}

// The window w(s) from the `harmonics` at s, which runs from 0 to 1 across
// the width. The window is 1 at its center and about 6·10⁻⁵ at either edge.
// Unitless.
UMBRA_HOST_DEVICE inline float Window(const Harmonics& harmonics)
    UMBRA_NONBLOCKING {
  return kA0 - (kA1 * harmonics.cos_1) + (kA2 * harmonics.cos_2) -
         (kA3 * harmonics.cos_3);
}

// C(s) by its closed form, at s = `across`, from the `harmonics` at s:
//
//   C(s) = [a₀ s − a₁/(2π) sin(2πs) + a₂/(4π) sin(4πs)
//           − a₃/(6π) sin(6πs)] / a₀
UMBRA_HOST_DEVICE inline float ClosedForm(
    float across, const Harmonics& harmonics) UMBRA_NONBLOCKING {
  const float integral = (kA0 * across) - (kA1 / kTwoPi * harmonics.sin_1) +
                         (kA2 / (2.0F * kTwoPi) * harmonics.sin_2) -
                         (kA3 / (3.0F * kTwoPi) * harmonics.sin_3);
  return integral / kA0;
}

// Where Cumulative hands over from its series about s = 0 to the closed
// form. That is s = 1/4, an offset of 3/8 of a pixel left of the center.
inline constexpr float kSeriesEnd = 0.25F;
// The number of terms of that series, d₀ to d₁₁. The first term left out,
// of s²⁵, is at most 2.2·10⁻¹⁰ of C below s = 1/4. That is far under
// float's rounding.
inline constexpr std::size_t kSeriesTerms = 12;

// C(s) and its slope C'(s) at one s. Each Newton step of InverseCumulative
// takes the two together.
template <typename T>
struct CumulativeValue {
  // C(s), the fraction of the distribution below s, within [0, 1].
  T value{};
  // C'(s) = w(s) / a₀, the density per unit of s. It lies between
  // w(0) / a₀ ≈ 1.7·10⁻⁴ at the edges and 1 / a₀ ≈ 2.8 at the center.
  T slope{};
};

// One term of the Taylor series of C and of C' about s = 0, the term of
// one k.
template <typename T>
struct SeriesTerm {
  // dₖ, of the series C(s) = Σₖ dₖ s²ᵏ⁺¹.
  T cumulative{};
  // (2k + 1) dₖ, of the series C'(s) = Σₖ (2k + 1) dₖ s²ᵏ.
  T slope{};
};

// The terms of the series of C and C' about s = 0, `Terms` of them, highest
// k first. Horner's rule takes them in that order.
template <typename T, std::size_t Terms>
using CumulativeSeries = std::array<SeriesTerm<T>, Terms>;

// The terms of the series of C and C' about s = 0, in double, lowest k
// first, for k from 0 to `Terms` − 1.
//
// Each cosine has the series cos(x) = Σₖ (−1)ᵏ x²ᵏ / (2k)!. Put x = 2πms
// for the term of period 1/m. Then w(s) = Σₖ cₖ s²ᵏ, with
//
//   c₀ = a₀ − a₁ + a₂ − a₃ = w(0)
//   cₖ = (−1)ᵏ (2π)²ᵏ / (2k)! · (−a₁ + 4ᵏ a₂ − 9ᵏ a₃)   for k ≥ 1
//
// C' is w / a₀, so its coefficients are cₖ / a₀. Integrating term by term
// from 0 gives C's, dₖ = cₖ / ((2k + 1) a₀).
//
// The function computes the coefficients in double, from the float
// coefficients of the closed form. So w(0) ≈ 6·10⁻⁵ does not keep the
// rounding of the four coefficients that cancel to it.
template <std::size_t Terms>
constexpr CumulativeSeries<double, Terms> DoubleSeries() {
  const auto a_0 = static_cast<double>(kA0);
  const auto a_1 = static_cast<double>(kA1);
  const auto a_2 = static_cast<double>(kA2);
  const auto a_3 = static_cast<double>(kA3);
  const double two_pi_squared = 4.0 * std::numbers::pi * std::numbers::pi;
  // The k of the term being filled. Then the factors of its cₖ:
  // (−1)ᵏ (2π)²ᵏ / (2k)!, 4ᵏ and 9ᵏ.
  int order = 0;
  double factor = 1.0;
  double four_power = 1.0;
  double nine_power = 1.0;
  CumulativeSeries<double, Terms> series{};
  for (SeriesTerm<double>& term : series) {
    // At k = 0 the factors are all 1, and cₖ is c₀.
    const double window_coefficient =
        (order == 0 ? a_0 : 0.0) +
        (factor * (-a_1 + (four_power * a_2) - (nine_power * a_3)));
    term.slope = window_coefficient / a_0;
    term.cumulative = term.slope / ((2.0 * order) + 1.0);
    ++order;
    factor *= -two_pi_squared / (((2.0 * order) - 1.0) * (2.0 * order));
    four_power *= 4.0;
    nine_power *= 9.0;
  }
  return series;
}

// The terms of the series of C and C' about s = 0, highest k first, each
// coefficient rounded once to T from DoubleSeries.
template <typename T, std::size_t Terms>
constexpr CumulativeSeries<T, Terms> CumulativeSeriesOf() {
  CumulativeSeries<T, Terms> series{};
  std::ranges::transform(DoubleSeries<Terms>(), series.rbegin(),
                         [](const SeriesTerm<double>& term) {
                           return SeriesTerm<T>{
                               .cumulative = static_cast<T>(term.cumulative),
                               .slope = static_cast<T>(term.slope),
                           };
                         });
  return series;
}

// C(s) and C'(s) at s = `across`, from the terms of `series`. The function
// sums both series by Horner's rule in s².
template <typename T, std::size_t Terms>
UMBRA_HOST_DEVICE constexpr CumulativeValue<T> SumSeries(
    const CumulativeSeries<T, Terms>& series, T across) UMBRA_NONBLOCKING {
  const T square = across * across;
  CumulativeValue<T> sum;
  for (const SeriesTerm<T>& term : series) {
    sum.value = (sum.value * square) + term.cumulative;
    sum.slope = (sum.slope * square) + term.slope;
  }
  sum.value *= across;
  return sum;
}

// The fraction C(s) of the window's integral from 0 to s = `across`, and
// its slope C'(s) = w(s) / a₀. C is the filter's cumulative distribution
// along one axis. It rises from 0 at s = 0 to 1 at s = 1. C always
// increases, since its slope is positive.
//
// The closed form (ClosedForm) is a sum of terms of about 0.1. Near s = 0,
// those terms cancel to a value thousands of times smaller. C grows there
// only as fast as the window, from w(0) ≈ 6·10⁻⁵. The sum keeps the terms'
// absolute rounding, a few times 10⁻⁸. So the sum loses C's relative
// precision where C is small. The root of C(s) = u then moves by a₀/w(s)
// times that rounding. That is up to 1.5·10⁻⁵ of a pixel, enough to put
// neighboring uniforms out of order.
//
// So below s = 1/4, C and C' come from their Taylor series instead
// (DoubleSeries). The magnitudes of C's terms sum to less than 1.2
// times C, so the terms hardly cancel. Measured over every float below
// 1/4, the series lies within 3.2·10⁻⁷ of C, relative to C. Its
// truncation lies within 2.2·10⁻¹⁰. The series takes no sine or cosine.
//
// From s = 1/4, where C ≈ 0.035, C and C' come from the closed form and
// the window, both from the one sine and cosine of HarmonicsAt. Measured
// over every float from 1/4 to 1, the closed form lies within 1.1·10⁻⁶ of
// C, relative to C. Sines of 4πs and 6πs from the math library give the
// same bound, so the identities cost no precision. The error is largest at
// s = 1/4, and shrinks as C grows. The two forms differ by no more at the
// handover.
//
// Each bound holds with and without FMA contraction, the larger of the
// two. The reference is C in long double, from the same float
// coefficients.
UMBRA_HOST_DEVICE inline CumulativeValue<float> Cumulative(float across)
    UMBRA_NONBLOCKING {
  if (across < kSeriesEnd) {
    constexpr CumulativeSeries<float, kSeriesTerms> kSeries =
        CumulativeSeriesOf<float, kSeriesTerms>();
    return SumSeries(kSeries, across);
  }
  const Harmonics harmonics = HarmonicsAt(across);
  return {
      .value = ClosedForm(across, harmonics),
      .slope = Window(harmonics) / kA0,
  };
}

}  // namespace umbra::render::backend::pixel::pixel_filter_internal

UMBRA_ASSUME_NONNULL_END
