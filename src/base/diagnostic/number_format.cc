// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes durations, rates and counts with std::format, whose default formatting
// ignores the locale. include/umbra/base/diagnostic/number_format.h shows what
// each looks like.
//
// Rounding at the edge of a unit. Rounding may carry a number into the next
// unit. For example, 999.6 ms rounds to 1000 ms, which is a whole second. The
// text has to be "1.00 s", and never "1000 ms". So each step below chooses the
// unit by what the rounded number would read:
//
// 1. A duration tries whole milliseconds first, then hundredths of a second.
//    It takes the first form whose rounded value stays below the next unit.
//    From a minute on, quantity::FormatMinutesAndHours writes it
//    (include/umbra/base/quantity/quantity_format.h).
// 2. A rate is divided by 1000, and moves to the next prefix, for as long as
//    it would read "1000.0" or more. For example, 999,960 samples per second
//    are 999.96 thousand, which would read "1000.0 k". So the rate is divided
//    once more, and reads "1.0 M".
// 3. A count below 10 million is written in full, its digits grouped by three
//    from the right. A larger count is written in millions with one decimal. If
//    that would read "1000.0M", the count is written in billions.

#include "umbra/base/diagnostic/number_format.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/quantity/quantity_format.h"

namespace umbra::base::diagnostic {
namespace {

// The value from which a rate moves to the next SI prefix. With one decimal,
// a value of 999.95 or more would round to "1000.0".
constexpr double kDecimalLimit = 999.95;
// The step between SI prefixes.
constexpr double kThousand = 1000.0;

// The SI prefixes, each 1000 times the one before, from none to exa (10¹⁸).
// A uint64_t count stays below 2⁶⁴ ≈ 1.8 · 10¹⁹, so exa is the last prefix
// it needs.
constexpr std::array<std::string_view, 7> kSiPrefixes = {
    "", "k", "M", "G", "T", "P", "E",
};

// A value divided by a base until it is below a limit, or until the
// prefixes run out, with the index of its prefix.
struct Scaled {
  // The value in units of its prefix.
  double value = 0.0;
  // The index of the prefix in kSiPrefixes, or 0 for none.
  std::size_t prefix = 0;
};

// Divides `value` by `base` while it is at least `limit` and a next prefix
// remains among `prefixes`. See Scaled.
Scaled Scale(double value, double base, double limit, std::size_t prefixes) {
  Scaled scaled{.value = value, .prefix = 0};
  while (scaled.value >= limit && scaled.prefix + 1 < prefixes) {
    scaled.value /= base;
    ++scaled.prefix;
  }
  return scaled;
}

// `count` in full, with a comma between each group of three digits from
// the right: "2,073,600".
std::string GroupThousands(std::uint64_t count) {
  constexpr std::size_t kGroup = 3;
  const std::string digits = std::format("{}", count);
  std::string grouped;
  for (std::size_t index = 0; index < digits.size(); ++index) {
    if (index > 0 && (digits.size() - index) % kGroup == 0) {
      grouped += ',';
    }
    grouped += digits.at(index);
  }
  return grouped;
}

}  // namespace

std::string FormatDuration(std::chrono::duration<double> time) {
  constexpr std::int64_t kMillisecondsPerSecond = 1000;
  constexpr std::int64_t kHundredthsPerMinute = 6000;
  constexpr std::int64_t kHundredthsPerSecond = 100;
  const double seconds = std::max(time.count(), 0.0);
  const std::int64_t milliseconds =
      std::llround(seconds * static_cast<double>(kMillisecondsPerSecond));
  if (milliseconds < kMillisecondsPerSecond) {
    return std::format("{} ms", milliseconds);
  }
  const std::int64_t hundredths =
      std::llround(seconds * static_cast<double>(kHundredthsPerSecond));
  if (hundredths < kHundredthsPerMinute) {
    return std::format("{}.{:02} s", hundredths / kHundredthsPerSecond,
                       hundredths % kHundredthsPerSecond);
  }
  return quantity::FormatMinutesAndHours(
      std::chrono::duration<double>(seconds));
}

std::string FormatRate(double per_second, std::string_view unit) {
  const Scaled scaled = Scale(std::max(per_second, 0.0), kThousand,
                              kDecimalLimit, kSiPrefixes.size());
  return std::format("{:.1f} {}{}/s", scaled.value,
                     kSiPrefixes.at(scaled.prefix), unit);
}

std::string FormatCount(std::uint64_t count) {
  constexpr std::uint64_t kShortenFrom = 10'000'000;
  constexpr double kMillion = 1e6;
  constexpr double kBillion = 1e9;
  // A count of 999.95 million or more would round to "1000.0M".
  constexpr double kMillionsLimit = 999.95;
  if (count < kShortenFrom) {
    return GroupThousands(count);
  }
  const double millions = static_cast<double>(count) / kMillion;
  if (millions < kMillionsLimit) {
    return std::format("{:.1f}M", millions);
  }
  return std::format("{:.1f}G", static_cast<double>(count) / kBillion);
}

}  // namespace umbra::base::diagnostic
