// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frames of a render are parsed, counted and computed. What they are is
// in include/umbra/coordinator/directory/frames.h.
//
// 1. Parse the time codes of --frames and the interval of --step. Each is a
//    decimal number with a digit first, after a minus sign if any. ".5", "1e3"
//    and "12 " are refused.
// 2. Count the frames of the range:
//
//      n = ⌊(end − start) / step + 10⁻⁹⌋ + 1
//
//    ⌊x⌋ is x rounded down. The division gives how many whole steps fit between
//    the two ends, and there is one more frame than steps. From 1 to 10 with a
//    step of 4, 2.25 steps fit, rounded down to 2, so there are 3 frames.
//
//    The 10⁻⁹ is there because the division is not exact. When 3 steps should
//    fit, it may give 2.9999999999999996, and rounding down would lose the last
//    frame.
// 3. Compute the time code of frame i as start + i × step, and round it to 9
//    decimals.

#include "umbra/coordinator/directory/frames.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Parses the number of a time code, or of an interval of them: an integer
// or a decimal fraction without an exponent ("12", "12.5", "-3"). Fails
// naming `what` and `text`.
std::expected<double, Error> ParseNumber(std::string_view text,
                                         std::string_view what) {
  // A digit leads, after the sign. So ".5" and "1...3" are malformed.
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

}  // namespace

std::expected<FrameRange, Error> ParseFrames(std::string_view text) {
  constexpr std::string_view kSeparator = "..";
  const std::size_t separator = text.find(kSeparator);
  const std::string_view first = text.substr(0, separator);
  const std::string_view last =
      separator == std::string_view::npos
          ? first
          : text.substr(separator + kSeparator.size());
  const auto start = ParseNumber(first, "first frame");
  if (!start.has_value()) {
    return std::unexpected(start.error());
  }
  const auto end = ParseNumber(last, "last frame");
  if (!end.has_value()) {
    return std::unexpected(end.error());
  }
  if (*start > *end) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("invalid frames '{}': the first frame follows the last",
                    text)));
  }
  return FrameRange{
      .start = base::quantity::TimeCode(*start),
      .end = base::quantity::TimeCode(*end),
  };
}

std::expected<base::quantity::TimeCodeInterval, Error> ParseStep(
    std::string_view text) {
  const auto step = ParseNumber(text, "step");
  if (!step.has_value()) {
    return std::unexpected(step.error());
  }
  if (*step <= 0.0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("invalid step '{}': it must be above 0", text)));
  }
  return base::quantity::TimeCodeInterval(*step);
}

std::expected<Frames, Error> Frames::Of(const FrameRange& range,
                                        base::quantity::TimeCodeInterval step) {
  // The most frames that a range gives: what a FrameCount holds.
  constexpr double kMaxCount =
      std::numeric_limits<base::quantity::FrameCount::Rep>::max();
  // How far below a whole number of steps still counts as that number, for a
  // division that misses it by rounding alone.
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
  return Frames(range, step,
                base::quantity::FrameCount(
                    static_cast<base::quantity::FrameCount::Rep>(count)));
}

std::optional<base::quantity::TimeCode> Frames::At(
    base::quantity::FrameIndex index) const {
  if (!range_.has_value()) {
    return std::nullopt;
  }
  // How many nanoframes make a time code. A time code is rounded to one.
  constexpr double kNanoframes = 1e9;
  const base::quantity::TimeCode time_code =
      range_->start + (static_cast<double>(index.Value()) * step_);
  return base::quantity::TimeCode(std::round(time_code.Value() * kNanoframes) /
                                  kNanoframes);
}

std::expected<Frames, Error> FramesOf(
    const std::optional<FrameRange>& requested,
    const std::optional<FrameRange>& stage,
    base::quantity::TimeCodeInterval step) {
  // ParseFrames has already checked that a requested range does not run
  // backward. Nothing has checked the stage's range.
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

}  // namespace umbra::coordinator::directory
