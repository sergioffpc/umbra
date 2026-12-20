// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes quantities for a person
// (include/umbra/base/quantity/quantity_format.h). This file chooses the prefix
// or division of time a value reads best in. It rounds the value to three
// significant digits.
//
// The value's order of magnitude chooses the prefix. The order is the
// whole part of the value's logarithm in the base of the prefixes' step:
//
//   log₁₀₀₀(10⁴ m) = 4/3, whole part 1, so 10⁴ m is written as 10 km
//
// Rounding may carry the number up to a whole step. 999.7 m rounds to
// 1000 m at three digits, which the next prefix reads better: "1 km". So
// the number is rounded before the prefix is settled.
//
// A percentage is a fraction counted in hundredths
// (include/umbra/base/quantity/fraction.h). It takes no prefix.

#include "umbra/base/quantity/quantity_format.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::quantity::quantity_format_internal {
namespace {

// The significant digits a number is written with.
constexpr int kSignificantDigits = 3;

// The decimals that give `value` three significant digits. It is 0 when
// the whole part has three digits or more.
int DecimalsOf(double value) {
  if (value == 0.0 || !std::isfinite(value)) {
    return 0;
  }
  const auto exponent =
      static_cast<int>(std::floor(std::log10(std::fabs(value))));
  return std::max(0, kSignificantDigits - 1 - exponent);
}

// `value` rounded to the decimals it is written with.
double Rounded(double value) {
  const double scale = std::pow(10.0, DecimalsOf(value));
  return std::round(value * scale) / scale;
}

// `value` with three significant digits, without the zeros that end a
// decimal.
std::string WriteNumber(double value) {
  const double rounded = Rounded(value);
  std::string text = std::format("{:.{}f}", rounded, DecimalsOf(rounded));
  if (text.contains('.')) {
    text.erase(text.find_last_not_of('0') + 1);
    if (text.ends_with('.')) {
      text.pop_back();
    }
  }
  return text == "-0" ? "0" : text;
}

// `value` in units of `symbol`, written under one of `prefixes`. Each
// prefix is `step` times the one before. The prefix at index `unprefixed`
// is the empty one. The chosen prefix gives a number in [1, step), or
// comes nearest when the prefixes run out.
template <std::size_t N>
std::string WritePrefixed(double value, std::string_view symbol,
                          const std::array<std::string_view, N>& prefixes,
                          std::size_t unprefixed, double step) {
  if (value == 0.0 || !std::isfinite(value)) {
    return std::format("{} {}", WriteNumber(value), symbol);
  }
  const double magnitude =
      std::floor(std::log(std::fabs(value)) / std::log(step));
  const double lowest = -static_cast<double>(unprefixed);
  const auto highest = static_cast<double>(N - 1 - unprefixed);
  double power = std::clamp(magnitude, lowest, highest);
  double number = Rounded(value / std::pow(step, power));
  if (std::fabs(number) >= step && power < highest) {
    power += 1.0;
    number = Rounded(value / std::pow(step, power));
  }
  const auto index = static_cast<std::size_t>(power - lowest);
  return std::format("{} {}{}", WriteNumber(number), prefixes.at(index),
                     symbol);
}

// `time` in the divisions of time. Below a minute, it takes an SI prefix of
// the second. From a minute, FormatMinutesAndHours writes it.
std::string WriteDuration(std::chrono::duration<double> time) {
  constexpr double kMinute = 60.0;
  // Time becomes text here, from its count of seconds.
  const double seconds = time.count();
  if (!std::isfinite(seconds) || std::fabs(Rounded(seconds)) < kMinute) {
    return WritePrefixed(seconds, "s", kSiPrefixes, kSiUnprefixed, 1000.0);
  }
  return FormatMinutesAndHours(time);
}

// `value` followed by `unit`, with a space between them. The degree sign
// takes no space: "90°".
std::string WriteIn(double value, std::string_view unit) {
  return std::format("{}{}{}", WriteNumber(value),
                     unit == Degree::kSymbol ? "" : " ", unit);
}

}  // namespace

std::string FormatScaled(double value, UnitScaling scaling,
                         std::string_view symbol) {
  switch (scaling) {
    case UnitScaling::kSi:
      return WritePrefixed(value, symbol, kSiPrefixes, kSiUnprefixed, 1000.0);
    case UnitScaling::kBinary:
      return WritePrefixed(value, symbol, kBinaryPrefixes, 0,
                           static_cast<double>(kKiB.Value()));
    case UnitScaling::kTime:
      // A quantity of time counts seconds.
      return WriteDuration(std::chrono::duration<double>(value));
    case UnitScaling::kFixed:
      return WriteIn(value, symbol);
  }
  UMBRA_UNREACHABLE("the switch names every scaling");
}

std::string FormatIn(double value, double factor, std::string_view unit) {
  return WriteIn(value / factor, unit);
}

std::string FormatPercentage(Fraction fraction, PercentageFormat format) {
  const double percentage = HundredthsOf(fraction);
  std::string number;
  if (!format.decimals.has_value()) {
    number = WriteNumber(percentage);
  } else {
    // std::format rounds a half to the even digit. A percentage rounds it
    // away from zero, so it is rounded before it is written.
    const double scale = std::pow(10.0, *format.decimals);
    number = std::format("{:.{}f}", std::round(percentage * scale) / scale,
                         *format.decimals);
  }
  return std::format("{:>{}}", number + "%", format.width);
}

}  // namespace umbra::base::quantity::quantity_format_internal

namespace umbra::base::quantity {

std::string FormatMinutesAndHours(std::chrono::duration<double> time) {
  constexpr double kSecondsPerMinute = 60.0;
  constexpr double kSecondsPerHour = 3600.0;
  constexpr std::uint64_t kSixty = 60;
  const std::string_view sign = time.count() < 0.0 ? "-" : "";
  const double seconds = std::fabs(time.count());
  if (std::round(seconds) < kSecondsPerHour) {
    const auto whole = static_cast<std::uint64_t>(std::round(seconds));
    return std::format("{}{} min {} s", sign, whole / kSixty, whole % kSixty);
  }
  const auto minutes =
      static_cast<std::uint64_t>(std::round(seconds / kSecondsPerMinute));
  return std::format("{}{} h {} min", sign, minutes / kSixty, minutes % kSixty);
}

}  // namespace umbra::base::quantity
