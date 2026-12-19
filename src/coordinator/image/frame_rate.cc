// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame rate is worked out as a fraction:
// 1. Snap a rate within 0.002 of an NTSC rate to that rate. The NTSC rates
//    are k × 1000/1001, for k in 24, 30, 48, 60 and 120. This step comes
//    first, since the closest fraction of a rounded 23.976 is 2997/125, not
//    24000/1001.
// 2. Otherwise expand the rate x as a continued fraction,
//    x = a₀ + 1/(a₁ + 1/(a₂ + …)). Its convergents pₙ/qₙ follow
//    pₙ = aₙ·pₙ₋₁ + pₙ₋₂ and qₙ = aₙ·qₙ₋₁ + qₙ₋₂. Each convergent is the
//    best approximation of x for its denominator. The expansion stops
//    before the next convergent's denominator would pass 1000.
// 3. Compare the last convergent with the semiconvergent
//    (pₙ₋₁ + k·pₙ)/(qₙ₋₁ + k·qₙ), for the largest k that keeps the
//    denominator at most 1000. The closest fraction is one of the two.

#include "umbra/coordinator/image/frame_rate.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::coordinator::image {
namespace {

using ::umbra::base::quantity::Rational;

// Returns the NTSC rate within 0.002 of `rate`, if any. An NTSC rate is a
// film or television rate of k frames per second, slowed by 1000/1001.
// Color NTSC broadcast needed that slowdown.
std::optional<Rational> NtscRateOf(double rate) {
  constexpr std::array<std::int32_t, 5> kBases{24, 30, 48, 60, 120};
  constexpr double kTolerance = 0.002;
  // The slowdown, 1000/1001, as its numerator and denominator.
  constexpr std::int32_t kSlowdownNumerator = 1000;
  constexpr std::int32_t kSlowdownDenominator = 1001;
  for (const std::int32_t base : kBases) {
    const double ntsc = static_cast<double>(base * kSlowdownNumerator) /
                        static_cast<double>(kSlowdownDenominator);
    if (std::abs(rate - ntsc) < kTolerance) {
      return Rational(base * kSlowdownNumerator, kSlowdownDenominator);
    }
  }
  return std::nullopt;
}

// A fraction p/q, both integers held exactly as doubles.
struct Fraction {
  // At least 0, as the rates are.
  double numerator = 0.0;
  // At least 0. It is 0 only in the 1/0 that seeds the convergents.
  double denominator = 1.0;
};

// The largest denominator of a frame rate's fraction. Every decimal of
// three places is exact over it.
constexpr double kMaxDenominator = 1000.0;

// Returns the fraction closest to `value`, a rate above 0, whose
// denominator is at most kMaxDenominator. The result is the last convergent
// of the continued fraction, or the semiconvergent past it, whichever is
// closer.
Fraction ClosestFractionOf(double value) {
  // The convergents pₙ₋₁/qₙ₋₁ and pₙ/qₙ, seeded with p₋₂/q₋₂ = 0/1 and
  // p₋₁/q₋₁ = 1/0.
  Fraction before{.numerator = 0.0, .denominator = 1.0};
  Fraction last{.numerator = 1.0, .denominator = 0.0};
  // Returns (pₙ₋₁ + steps·pₙ)/(qₙ₋₁ + steps·qₙ). With steps = aₙ₊₁ it is
  // the next convergent. With fewer steps it is a semiconvergent.
  const auto advance = [&before, &last](double steps) {
    return Fraction{
        .numerator = before.numerator + (steps * last.numerator),
        .denominator = before.denominator + (steps * last.denominator),
    };
  };
  double remainder = value;
  while (true) {
    const double term = std::floor(remainder);
    const Fraction next = advance(term);
    if (next.denominator > kMaxDenominator) {
      break;
    }
    before = last;
    last = next;
    // An exact fraction ends the expansion.
    const double fraction = remainder - term;
    if (fraction <= 0.0) {
      break;
    }
    remainder = 1.0 / fraction;
  }
  // The semiconvergent of the most steps of qₙ that fit. The loop's first
  // iteration always fits, so qₙ is at least 1.
  const double steps =
      std::floor((kMaxDenominator - before.denominator) / last.denominator);
  const Fraction semi = advance(steps);
  const double semi_error =
      std::abs(value - (semi.numerator / semi.denominator));
  const double last_error =
      std::abs(value - (last.numerator / last.denominator));
  return semi_error < last_error ? semi : last;
}

}  // namespace

std::optional<Rational> FrameRateOf(
    base::quantity::TimeCodesPerSecond time_codes_per_second) {
  // Above this rate, frames = rate × seconds could pass 2³¹.
  constexpr double kMaxRate = 1e6;
  // The rate as a number, which the fraction is fitted to.
  const double rate = time_codes_per_second.Value();
  if (!std::isfinite(rate) || rate <= 0.0 || rate > kMaxRate) {
    return std::nullopt;
  }
  if (const std::optional<Rational> ntsc = NtscRateOf(rate);
      ntsc.has_value()) {
    return ntsc;
  }
  const Fraction closest = ClosestFractionOf(rate);
  if (closest.numerator <= 0.0) {
    return std::nullopt;
  }
  return Rational(static_cast<std::int32_t>(closest.numerator),
                  static_cast<std::int32_t>(closest.denominator));
}

}  // namespace umbra::coordinator::image
