// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the umbra app works out the frames of a render.
//
// 1. Parse each time code of --frames and --step as a fixed-point decimal,
//    rejecting a leading dot, an exponent, trailing text and infinities.
// 2. Count the frames of a range, n = ⌊(end − start) / step + 10⁻⁹⌋ + 1,
//    where the 10⁻⁹ lets a step that misses the end only by rounding still
//    reach it; refuse n above 2⁵³, past which a double no longer holds
//    every frame index exactly.
// 3. Give frame i as start + i × step, rounded to the nearest 10⁻⁹.
//
// How it works out a frame rate as a fraction:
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

#include "frames.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

#include "umbra/core/error.h"

namespace umbra {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// A time code: an integer or a decimal fraction ("12", "12.5", "-3"),
// without an exponent. Fails naming `what` and `text`.
std::expected<double, Error> ParseTimeCode(std::string_view text,
                                           std::string_view what) {
  // A digit leads, after the sign: ".5" and "1...3" are malformed.
  const std::string_view digits = text.starts_with('-') ? text.substr(1) : text;
  const bool leads_with_digit =
      !digits.empty() && digits.front() >= '0' && digits.front() <= '9';
  double value = 0.0;
  const char* const first = std::to_address(text.begin());
  const char* const last = std::to_address(text.end());
  const auto [end, error] =
      std::from_chars(first, last, value, std::chars_format::fixed);
  const bool is_whole = end == last;
  if (!leads_with_digit || error != std::errc() || !is_whole ||
      !std::isfinite(value)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("invalid {} '{}': a time code such as 12 or 12.5 is "
                          "expected",
                          what, text)));
  }
  return value;
}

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

std::expected<FrameRange, Error> ParseFrames(std::string_view text) {
  constexpr std::string_view kSeparator = "..";
  const std::size_t separator = text.find(kSeparator);
  const std::string_view first = text.substr(0, separator);
  const std::string_view last =
      separator == std::string_view::npos
          ? first
          : text.substr(separator + kSeparator.size());
  const auto start = ParseTimeCode(first, "first frame");
  if (!start.has_value()) {
    return std::unexpected(start.error());
  }
  const auto end = ParseTimeCode(last, "last frame");
  if (!end.has_value()) {
    return std::unexpected(end.error());
  }
  if (*start > *end) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("invalid frames '{}': the first frame follows the last",
                    text)));
  }
  return FrameRange{.start = *start, .end = *end};
}

std::expected<double, Error> ParseStep(std::string_view text) {
  const auto step = ParseTimeCode(text, "step");
  if (!step.has_value()) {
    return step;
  }
  if (*step <= 0.0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("invalid step '{}': it must be above 0", text)));
  }
  return step;
}

std::expected<Frames, Error> Frames::Of(const FrameRange& range, double step) {
  // The most frames a range gives: its frame indices stay exact.
  constexpr double kMaxCount = 9007199254740992.0;  // 2^53
  // A step that does not divide the range exactly still reaches its end
  // when it misses it by rounding alone.
  constexpr double kTolerance = 1e-9;
  const double count =
      std::floor(((range.end - range.start) / step) + kTolerance) + 1.0;
  if (count > kMaxCount) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("{:.3g} frames, more than one process renders; "
                          "give fewer --frames or a larger --step",
                          count)));
  }
  return Frames(range, step, static_cast<std::uint64_t>(count));
}

std::optional<double> Frames::At(std::uint64_t index) const {
  if (!range_.has_value()) {
    return std::nullopt;
  }
  // Nanoframes per time code: the precision a frame is rounded to.
  constexpr double kNanoframes = 1e9;
  const double frame = range_->start + (static_cast<double>(index) * step_);
  return std::round(frame * kNanoframes) / kNanoframes;
}

std::expected<Frames, Error> FramesOf(
    const std::optional<FrameRange>& requested,
    const std::optional<FrameRange>& stage, double step) {
  // ParseFrames has already ordered a requested range; the stage's is
  // checked here.
  if (requested.has_value()) {
    return Frames::Of(*requested, step);
  }
  if (!stage.has_value()) {
    return Frames();
  }
  if (stage->start > stage->end) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("the stage's endTimeCode, {}, precedes its "
                          "startTimeCode, {}; give --frames",
                          stage->end, stage->start)));
  }
  return Frames::Of(*stage, step);
}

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

}  // namespace umbra
