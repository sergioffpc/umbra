// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the interval of `umbra render` is read. See intervals.h.
//
// 1. ParseInterval reads the count, then its unit, and refuses an interval
//    beyond a year, far longer than any render, so that the seconds never
//    overflow.

#include "intervals.h"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <string_view>
#include <system_error>

#include "umbra/core/error.h"

namespace umbra {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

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

}  // namespace umbra
