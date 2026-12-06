// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How --time-limit is read (include/umbra/coordinator/time_limit.h): each
// part of the text is a whole number and its unit, read left to right; a
// unit must be smaller than the one before, so that "1h30m" reads one way
// only, and the parts add up.

#include "umbra/coordinator/time_limit.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <system_error>

#include "umbra/core/error.h"

namespace umbra::coordinator {
namespace {

using core::Error;
using core::ErrorCode;

// A unit of --time-limit: its letter and its seconds, largest first.
struct Unit {
  char letter;
  std::int64_t seconds;
};

constexpr std::array<Unit, 3> kUnits = {
    Unit{.letter = 'h', .seconds = 3600},
    Unit{.letter = 'm', .seconds = 60},
    Unit{.letter = 's', .seconds = 1},
};

// The error of a malformed `text`.
Error Malformed(std::string_view text) {
  return {ErrorCode::kInvalidArgument,
          std::format("render: --time-limit needs a duration above zero in "
                      "whole hours, minutes and seconds, such as 90s, 45m, "
                      "8h or 1h30m, not '{}'",
                      text)};
}

// A part of --time-limit: its count, and its unit's index in kUnits.
struct Part {
  std::int64_t count;
  std::size_t unit;
};

// The part at the start of `rest`, a count and the letter of a unit from
// kUnits[next] on, its length in `length`; none when it is not one.
std::optional<Part> PartOf(std::string_view rest, std::size_t next,
                           std::size_t& length) {
  const std::size_t digits = rest.find_first_not_of("0123456789");
  if (digits == 0 || digits == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view number = rest.substr(0, digits);
  std::int64_t count = 0;
  const auto [end, error] = std::from_chars(
      std::to_address(number.begin()), std::to_address(number.end()), count);
  if (error != std::errc() || end != std::to_address(number.end())) {
    return std::nullopt;
  }
  std::size_t unit = next;
  while (unit < kUnits.size() && kUnits.at(unit).letter != rest.at(digits)) {
    ++unit;
  }
  if (unit == kUnits.size()) {
    return std::nullopt;
  }
  length = digits + 1;
  return Part{.count = count, .unit = unit};
}

}  // namespace

std::expected<std::chrono::seconds, Error> ParseTimeLimit(
    std::string_view text) {
  std::int64_t total = 0;
  // The units still allowed: from kUnits[next] on.
  std::size_t next = 0;
  std::string_view rest = text;
  while (!rest.empty()) {
    std::size_t length = 0;
    const std::optional<Part> part = PartOf(rest, next, length);
    if (!part.has_value()) {
      return std::unexpected(Malformed(text));
    }
    const std::int64_t seconds = kUnits.at(part->unit).seconds;
    if (part->count >
        (std::numeric_limits<std::int64_t>::max() - total) / seconds) {
      return std::unexpected(Malformed(text));
    }
    total += part->count * seconds;
    next = part->unit + 1;
    rest.remove_prefix(length);
  }
  if (total == 0) {
    return std::unexpected(Malformed(text));
  }
  return std::chrono::seconds(total);
}

}  // namespace umbra::coordinator
