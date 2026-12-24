// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a rate, a decimal number, becomes a fraction.
//
// 1. The NTSC rates come first. They are 24, 30, 48, 60 and 120, each slowed by
//    1000/1001. A rate within 0.002 of one of them becomes that one. This is
//    also how close OpenEXR's own guessExactFps asks a rate to be. The step has
//    to come first: as a decimal, 23.976 is 2997/125 exactly, so step 2 would
//    never find 24000/1001.
// 2. Any other rate becomes the closest fraction whose denominator, the number
//    below the line, is at most 1000. The steps below find it without trying
//    all 1000 denominators.
//
// Continued fractions. Take the rate 23.98.
//
// - Its whole part is 23, and 0.98 is left. The first fraction is 23/1.
// - 0.98 is 1/1.0204..., and the whole part of 1.0204... is 1. The second
//   fraction is 23 + 1/1 = 24/1.
// - 0.0204... is left, which is 1/49. The third fraction is
//   23 + 1/(1 + 1/49) = 1199/50. Nothing is left, so it is exact.
//
// Each step takes the whole part, a term, and turns the rest upside down. A
// number written so is a continued fraction:
//
//   x = a₀ + 1/(a₁ + 1/(a₂ + …))
//
// The fractions on the way, here 23/1, 24/1 and 1199/50, are its convergents.
// Each comes closer to x than any fraction with a smaller denominator. The
// convergent pₙ/qₙ follows from its term aₙ and the two convergents before it:
//
//   pₙ = aₙ·pₙ₋₁ + pₙ₋₂,   qₙ = aₙ·qₙ₋₁ + qₙ₋₂
//
// The limit. The steps stop before a denominator would pass 1000. The last
// convergent may then not be the closest fraction. Take the rate 12.0006. Its
// first convergent is 12/1. The rest is 0.0006, or 1/1666.7, so the next
// denominator would be 1666. Between the two lie fractions made with a smaller
// term k in place of 1666, the semiconvergents:
//
//   (pₙ₋₁ + k·pₙ) / (qₙ₋₁ + k·qₙ)
//
// The largest k that keeps the denominator within 1000 gives 12001/1000, which
// is 12.001. It is wrong by 0.0004, and 12/1 by 0.0006, so 12001/1000 is the
// answer. The closest fraction is always one of these two: the last convergent,
// or the semiconvergent of the largest k.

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

// Returns the NTSC rate within 0.002 of `rate`, if any. An NTSC rate is a whole
// number of frames per second, slowed by 1000/1001
// (include/umbra/base/quantity/rational.h).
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

// The largest denominator of a frame rate's fraction. Every decimal of up to
// three places is exact with it, as a number of thousandths.
constexpr double kMaxDenominator = 1000.0;

// Returns the fraction closest to `value`, a rate above 0, whose
// denominator is at most kMaxDenominator. See Continued fractions, at the top
// of this file.
Fraction ClosestFractionOf(double value) {
  // The last two convergents, pₙ₋₁/qₙ₋₁ and pₙ/qₙ. Before the first term, 0/1
  // and 1/0 stand in for them, so that the term a₀ gives a₀/1.
  Fraction before{.numerator = 0.0, .denominator = 1.0};
  Fraction last{.numerator = 1.0, .denominator = 0.0};
  // Returns (pₙ₋₁ + steps·pₙ)/(qₙ₋₁ + steps·qₙ): the next convergent when
  // `steps` is the next term, and a semiconvergent when it is smaller.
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
    // Nothing is left: the fraction is exact.
    const double fraction = remainder - term;
    if (fraction <= 0.0) {
      break;
    }
    remainder = 1.0 / fraction;
  }
  // The semiconvergent of the largest k that fits. The loop's first
  // denominator is 1, which always fits. So qₙ is at least 1 here.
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
  // The numerator is about the rate times the denominator, so at most
  // 10⁶ × 1000 = 10⁹. That fits the 32 bits of a Rational's numerator.
  constexpr double kMaxRate = 1e6;
  // The rate as a plain number, for the arithmetic below.
  const double rate = time_codes_per_second.Value();
  if (!std::isfinite(rate) || rate <= 0.0 || rate > kMaxRate) {
    return std::nullopt;
  }
  if (const std::optional<Rational> ntsc = NtscRateOf(rate); ntsc.has_value()) {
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
