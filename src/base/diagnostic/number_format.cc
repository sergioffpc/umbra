// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Formats durations, rates, sizes and counts for stderr with std::format.
// The default formatting of std::format ignores the locale.
// include/umbra/base/diagnostic/number_format.h shows what each looks like.
//
// 1. A duration is rounded in the unit of each form, finest first. It takes
//    the first form whose rounded value stays below the next unit. 999.6 ms
//    rounds to 1000 ms, so it is shown as "1.00 s", never "1000 ms".
// 2. A rate is divided by 1000, and a size by 1024, while it would round
//    to four digits before the decimal point. The shown value thus never
//    reads "1000.0 k" where "1.0 M" is meant.
// 3. A count below 10 million is written in full, its digits grouped by
//    three from the right. A larger count is rounded to tenths of a
//    million. Once that rounding reaches 1000.0M, it is rounded to tenths
//    of a billion.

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

namespace umbra::base::diagnostic {
namespace {

// The value from which a rate moves to the next SI prefix. A value of
// 999.95 or more would round to "1000.0" at one decimal.
constexpr double kDecimalLimit = 999.95;
// The value from which a size moves to the next binary prefix. A value of
// 1023.95 or more would round to "1024.0".
constexpr double kBinaryLimit = 1023.95;
// The step between SI prefixes.
constexpr double kThousand = 1000.0;
// The step between binary prefixes.
constexpr double kKibi = 1024.0;

// The SI prefixes, from none to exa (10¹⁸). A uint64_t count stays below
// 2⁶⁴ ≈ 1.8 · 10¹⁹, so exa is the last prefix it needs.
constexpr std::array<std::string_view, 7> kSiPrefixes = {
    "", "k", "M", "G", "T", "P", "E",
};
// The units of a size, from bytes to exbibytes (2⁶⁰ bytes). Exbibytes are
// the last unit a uint64_t needs.
constexpr std::array<std::string_view, 7> kBinaryUnits = {
    "B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB",
};

// A value divided by a base until it is below a limit, or until the
// prefixes run out, with the index of its prefix.
struct Scaled {
  // The value in units of its prefix.
  double value = 0.0;
  // The index of the prefix in kSiPrefixes or kBinaryUnits, or 0 for
  // none.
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
  constexpr std::int64_t kSecondsPerMinute = 60;
  constexpr std::int64_t kSecondsPerHour = 3600;
  constexpr std::int64_t kMinutesPerHour = 60;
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
  const std::int64_t whole = std::llround(seconds);
  if (whole < kSecondsPerHour) {
    return std::format("{} min {} s", whole / kSecondsPerMinute,
                       whole % kSecondsPerMinute);
  }
  const std::int64_t minutes =
      std::llround(seconds / static_cast<double>(kSecondsPerMinute));
  return std::format("{} h {} min", minutes / kMinutesPerHour,
                     minutes % kMinutesPerHour);
}

std::string FormatRate(double per_second, std::string_view unit) {
  const Scaled scaled = Scale(std::max(per_second, 0.0), kThousand,
                              kDecimalLimit, kSiPrefixes.size());
  return std::format("{:.1f} {}{}/s", scaled.value,
                     kSiPrefixes.at(scaled.prefix), unit);
}

std::string FormatBytes(std::uint64_t bytes) {
  if (static_cast<double>(bytes) < kKibi) {
    return std::format("{} B", bytes);
  }
  const Scaled scaled = Scale(static_cast<double>(bytes), kKibi, kBinaryLimit,
                              kBinaryUnits.size());
  return std::format("{:.1f} {}", scaled.value, kBinaryUnits.at(scaled.prefix));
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
