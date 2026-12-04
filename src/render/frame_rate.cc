// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame rate is worked out as a fraction:
// 1. Snap a rate within 0.002 of an NTSC rate, k × 1000/1001 for k in 24,
//    30, 48, 60 and 120, to it, checked first since the closest fraction
//    of a rounded 23.976 is 2997/125, not 24000/1001.
// 2. Otherwise expand the rate as a continued fraction,
//    x = a₀ + 1/(a₁ + 1/(a₂ + …)), whose convergents pₙ/qₙ, with
//    pₙ = aₙ·pₙ₋₁ + pₙ₋₂ and qₙ = aₙ·qₙ₋₁ + qₙ₋₂, are the best
//    approximations of x for their denominators, until the next would pass
//    1000.
// 3. Compare the last convergent with the semiconvergent
//    (pₙ₋₁ + k·pₙ)/(qₙ₋₁ + k·qₙ) of the largest k that keeps the
//    denominator at most 1000: the closest fraction is one of the two.

#include "umbra/render/frame_rate.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace umbra::render {
namespace {

// The NTSC rate within 0.002 of `rate`, if any: one of the film and
// television rates of k frames per second slowed by 1000/1001, which colour
// NTSC broadcast needed.
std::optional<FrameRate> NtscRateOf(double rate) {
  constexpr std::array<std::int32_t, 5> kBases{24, 30, 48, 60, 120};
  constexpr double kTolerance = 0.002;
  // The slowdown, 1000/1001, as its numerator and denominator.
  constexpr std::int32_t kSlowdownNumerator = 1000;
  constexpr std::uint32_t kSlowdownDenominator = 1001;
  for (const std::int32_t base : kBases) {
    const double ntsc = static_cast<double>(base * kSlowdownNumerator) /
                        static_cast<double>(kSlowdownDenominator);
    if (std::abs(rate - ntsc) < kTolerance) {
      return FrameRate{
          .frames = base * kSlowdownNumerator,
          .seconds = kSlowdownDenominator,
      };
    }
  }
  return std::nullopt;
}

// A fraction p/q, both integers held exactly as doubles.
struct Fraction {
  // At least 0, as the rates are.
  double numerator = 0.0;
  // At least 0; 0 only for the 1/0 that seeds the convergents.
  double denominator = 1.0;
};

// The largest denominator of a frame rate's fraction: every decimal of
// three places is exact over it.
constexpr double kMaxDenominator = 1000.0;

// The fraction closest to `value`, a rate above 0, whose denominator is at
// most kMaxDenominator: the last convergent of its continued fraction, or the
// semiconvergent past it, whichever is closer.
Fraction ClosestFractionOf(double value) {
  // The convergents pₙ₋₁/qₙ₋₁ and pₙ/qₙ, from p₋₂/q₋₂ = 0/1 and
  // p₋₁/q₋₁ = 1/0.
  Fraction before{.numerator = 0.0, .denominator = 1.0};
  Fraction last{.numerator = 1.0, .denominator = 0.0};
  // (pₙ₋₁ + steps·pₙ)/(qₙ₋₁ + steps·qₙ): the next convergent for steps aₙ₊₁,
  // a semiconvergent for fewer.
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
  // The semiconvergent of the most steps of qₙ that fit; the first pass
  // always fits, so qₙ is at least 1.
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

std::optional<FrameRate> FrameRateOf(double time_codes_per_second) {
  // Past it, frames = rate × seconds could pass 2³¹.
  constexpr double kMaxRate = 1e6;
  if (!std::isfinite(time_codes_per_second) || time_codes_per_second <= 0.0 ||
      time_codes_per_second > kMaxRate) {
    return std::nullopt;
  }
  if (const std::optional<FrameRate> ntsc = NtscRateOf(time_codes_per_second);
      ntsc.has_value()) {
    return ntsc;
  }
  const Fraction closest = ClosestFractionOf(time_codes_per_second);
  if (closest.numerator <= 0.0) {
    return std::nullopt;
  }
  return FrameRate{
      .frames = static_cast<std::int32_t>(closest.numerator),
      .seconds = static_cast<std::uint32_t>(closest.denominator),
  };
}

}  // namespace umbra::render
