// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pixel filter's cumulative distribution C along one axis, and its slope
// C'. C(s) is the share of a pixel's samples that land to the left of s, where
// s runs from 0 to 1 across the filter. The slope C'(s) says how fast that
// share grows at s. It is w(s) / a₀, with w the filter's window.
// include/umbra/render/backend/pixel/pixel_filter.h explains the filter, and
// solves C(s) = u with both numbers. This file computes them, cheaply and
// within the errors it states.
//
// The problem. C has a formula, its closed form (ClosedForm). It adds and
// subtracts four terms. Near s = 0 the terms are large, and what is left of
// them is tiny. At s = 0.01, before the division by a₀, they are
//
//   0.0035875 − 0.0048797 + 0.0014091 − 0.0001161 = 0.0000008
//
// A float holds about seven digits of each number. The first digits of the
// four terms cancel each other, and only the last few digits are left to make
// the result. Those are the digits that rounding spoils. So C comes out with a
// few right digits instead of seven. This is called cancellation. Two uniforms
// that are neighbors could then lead to offsets in the wrong order.
//
// The solution. C is computed in one of two ways:
//
// - below s = 1/4, from a series, whose terms hardly cancel;
// - from s = 1/4, from the closed form, where C is large enough.
//
// Taylor series. A Taylor series writes a curve as a sum of powers: a number
// times s, plus another times s³, and so on. The sum has no end, but close to
// s = 0 each higher power is so small that a few terms are enough. The numbers
// are always the same, so the compiler computes them. For C at s = 0.1:
//
//   C(s) = d₀ s      + d₁ s³     + d₂ s⁵     + the rest
//        = 0.0000167 + 0.0005189 + 0.0002991 − 0.0000009 = 0.0008338
//
// The large terms have the same sign, so they add up and do not cancel. The
// code sums twelve terms.
//
// Fewer sines and cosines. The closed form needs the sines of 2πs, 4πs and
// 6πs, and the slope needs their cosines. Each one costs a call into the math
// library. But 4πs and 6πs are two and three times 2πs. The multiple-angle
// identities give the sine and the cosine of twice and three times an angle
// from those of the angle. So a Newton step calls the library twice, not six
// times.
//
// The code is single-source (include/umbra/base/core/single_source.h), and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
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
// sum to 1, the window's value at its center. a₀ is also the window's average
// over its width, s from 0 to 1.
inline constexpr float kA0 = 0.35875F;
// See kA0.
inline constexpr float kA1 = 0.48829F;
// See kA0.
inline constexpr float kA2 = 0.14128F;
// See kA0.
inline constexpr float kA3 = 0.01168F;
// 2π. The window's cosines have periods of 1, 1/2 and 1/3 in s.
inline constexpr float kTwoPi = 2.0F * std::numbers::pi_v<float>;

// The cosines and sines of the window's three harmonics at one s. The
// harmonics are the waves that go once, twice and three times up and down
// across the filter: the angles 2πs, 4πs and 6πs. The window w sums the
// cosines, and the cumulative C sums the sines. Each lies within [−1, 1].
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
// The number of terms of that series, with the numbers d₀ to d₁₁. The first
// term left out, of s²⁵, is at most 2.2·10⁻¹⁰ of C below s = 1/4. That is far
// under float's rounding.
inline constexpr std::size_t kSeriesTerms = 12;

// C(s) and its slope C'(s) at one s. Each Newton step of InverseCumulative
// takes the two together.
template <typename T>
struct CumulativeValue {
  // C(s), the share of the samples that land to the left of s, within [0, 1].
  T value{};
  // C'(s) = w(s) / a₀, the density per unit of s. It lies between
  // w(0) / a₀ ≈ 1.7·10⁻⁴ at the edges and 1 / a₀ ≈ 2.8 at the center.
  T slope{};
};

// One term of the Taylor series of C and of C' about s = 0: what multiplies a
// power of s in each. Term k holds s²ᵏ⁺¹ in C and s²ᵏ in C'.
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
// The window is a sum of cosines, and a cosine has a known series:
//
//   cos(x) = 1 − x²/2 + x⁴/24 − … = Σₖ (−1)ᵏ x²ᵏ / (2k)!
//
// Put 2πs, 4πs and 6πs in the place of x, and add up what multiplies each power
// of s. That gives the window's own series, w(s) = Σₖ cₖ s²ᵏ, with
//
//   c₀ = a₀ − a₁ + a₂ − a₃ = w(0)
//   cₖ = (−1)ᵏ (2π)²ᵏ / (2k)! · (−a₁ + 4ᵏ a₂ − 9ᵏ a₃)   for k ≥ 1
//
// The slope C' is w / a₀, so its coefficients are cₖ / a₀. C adds up its slope
// from 0 to s. A slope of s²ᵏ adds up to s²ᵏ⁺¹ / (2k + 1). So C's coefficients
// are dₖ = cₖ / ((2k + 1) a₀).
//
// The four coefficients cancel to c₀ ≈ 6·10⁻⁵, so the function computes in
// double, where the rounding of that sum is too small to matter. It starts from
// the same float coefficients as the closed form, so that both compute one C.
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
// sums both series by Horner's rule. It starts from the highest term, and
// again and again multiplies by s² and adds the next term. For three terms and
// x = s², d₀ + d₁ x + d₂ x² is (d₂ x + d₁) x + d₀. No power is computed on its
// own.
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

// C(s) and its slope C'(s) = w(s) / a₀, at s = `across`. C is the filter's
// cumulative distribution along one axis, the share of the samples that land to
// the left of s. It rises from 0 at s = 0 to 1 at s = 1. It always increases,
// since its slope is positive.
//
// The closed form (ClosedForm) is precise only where C is large. Its terms
// reach about 0.1, and rounding them leaves an error of a few times 10⁻⁸ in
// their sum. That error is small next to 0.1, but not next to C near s = 0,
// where the terms cancel to a value thousands of times smaller. C is almost
// flat there, so an error in C moves the root of C(s) = u by a₀/w(s) times as
// much. That is up to 1.5·10⁻⁵ of a pixel, enough to put neighboring uniforms
// out of order.
//
// So below s = 1/4, C and C' come from their Taylor series instead
// (DoubleSeries). Without their signs, C's terms sum to less than 1.2 times C,
// so the terms hardly cancel. Measured over every float below 1/4, the series
// lies within 3.2·10⁻⁷ of C, relative to C. The terms left out add at most
// 2.2·10⁻¹⁰ to that. The series takes no sine or cosine.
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
