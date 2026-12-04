// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the intervals of `umbra render` are read. See intervals.h.
//
// 1. ParseInterval reads the count, then its unit, and refuses an interval
//    beyond a year, far longer than any render, so that the seconds never
//    overflow.
// 2. ParseFilmIntervals splits its value at the comma, if any, and reads
//    each part as a number of seconds, whole or not, above 0 and at most a
//    day: a T longer than that would leave a render node's passes unseen
//    for longer than any frame takes.

#include "intervals.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

#include "umbra/core/error.h"

namespace umbra {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The seconds of `text`, a number above 0 and at most a day; none for
// anything else.
std::optional<double> SecondsOf(std::string_view text) {
  constexpr double kDay = 24.0 * 3600.0;
  double seconds = 0.0;
  const char* const begin = std::to_address(text.begin());
  const char* const end = std::to_address(text.end());
  const auto [last, error] = std::from_chars(begin, end, seconds);
  if (error != std::errc() || last != end || text.empty() ||
      !std::isfinite(seconds) || seconds <= 0.0 || seconds > kDay) {
    return std::nullopt;
  }
  return seconds;
}

}  // namespace

std::expected<std::chrono::seconds, Error> ParseInterval(
    std::string_view text) {
  const auto invalid = [text] {
    return Error(ErrorCode::kInvalidArgument,
                 std::format("render: --checkpoint-interval: '{}' is no "
                             "interval: a whole number above 0, then s, m or "
                             "h (10m)",
                             text));
  };
  std::uint64_t count = 0;
  const char* const begin = std::to_address(text.begin());
  const auto [end, error] =
      std::from_chars(begin, std::to_address(text.end()), count);
  if (error != std::errc() || end == begin || count == 0) {
    return std::unexpected(invalid());
  }
  const std::string_view unit =
      text.substr(static_cast<std::size_t>(std::distance(begin, end)));
  constexpr std::uint64_t kSecondsPerMinute = 60;
  constexpr std::uint64_t kSecondsPerHour = 3600;
  std::uint64_t scale = 0;
  if (unit.empty() || unit == "s") {
    scale = 1;
  } else if (unit == "m") {
    scale = kSecondsPerMinute;
  } else if (unit == "h") {
    scale = kSecondsPerHour;
  } else {
    return std::unexpected(invalid());
  }
  // A year of seconds is far beyond any render, and far within the type.
  constexpr std::uint64_t kLongest = 366ULL * 24 * kSecondsPerHour;
  if (count > kLongest / scale) {
    return std::unexpected(invalid());
  }
  return std::chrono::seconds(static_cast<std::int64_t>(count * scale));
}

std::expected<FilmIntervals, Error> ParseFilmIntervals(std::string_view text) {
  const std::size_t comma = text.find(',');
  const std::optional<double> loopback = SecondsOf(text.substr(0, comma));
  const std::optional<double> network = comma == std::string_view::npos
                                            ? loopback
                                            : SecondsOf(text.substr(comma + 1));
  if (!loopback.has_value() || !network.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("render: --film-interval: '{}' is not "
                    "<loopback>,<network>: the seconds between two films of "
                    "a render node on this machine, then of one on another, "
                    "each above 0 and at most a day (1,30), or one number "
                    "for both",
                    text)));
  }
  return FilmIntervals{
      .loopback = std::chrono::duration<double>(*loopback),
      .network = std::chrono::duration<double>(*network),
  };
}

}  // namespace umbra
