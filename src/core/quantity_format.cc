// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes quantities for a person: chooses the prefix or the division of
// time a value reads best in, and rounds it to three significant digits
// (see include/umbra/core/quantity_format.h).
//
// A prefix is chosen from the value's order of magnitude, its logarithm
// in the base of the prefixes' step: that of 10⁴ meters in base 1000 is
// 4/3, whose whole part, 1, is the power of 1000 the kilo prefix stands
// for, so the value is written as 10 km. Rounding may carry the number up
// to a whole step (999.7 m is 1000 m at three digits), where the next
// prefix reads it better ("1 km"), so the number is rounded before the
// prefix is settled.

#include "umbra/core/quantity_format.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"

namespace umbra::core::quantity_format_internal {
namespace {

// The significant digits a number is written with.
constexpr int kSignificantDigits = 3;

// The decimals that give `value` its three significant digits, and none
// when its whole part has as many or more.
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

// `value` with its three significant digits, without the zeros that end
// a decimal.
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

// `value`, in units of `symbol` under the prefix at `unprefixed`, written
// under the one of `prefixes`, each `step` times the one before, that
// gives it a number from 1 to below `step`, or the nearest one.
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

// `seconds` with the divisions of time: an SI prefix of the second below a
// minute, then whole minutes and seconds, then whole hours and minutes.
// NOLINTNEXTLINE(umbra-unit-return,umbra-unit-parameter): time becomes text.
std::string WriteDuration(double seconds) {
  constexpr double kMinute = 60.0;
  constexpr double kHour = 3600.0;
  if (!std::isfinite(seconds) || std::fabs(Rounded(seconds)) < kMinute) {
    return WritePrefixed(seconds, "s", kSiPrefixes, kSiUnprefixed, 1000.0);
  }
  const std::string_view sign = seconds < 0.0 ? "-" : "";
  const double magnitude = std::fabs(seconds);
  if (std::round(magnitude) < kHour) {
    const auto whole = static_cast<std::uint64_t>(std::round(magnitude));
    return std::format("{}{} min {} s", sign, whole / 60U, whole % 60U);
  }
  const auto minutes =
      static_cast<std::uint64_t>(std::round(magnitude / kMinute));
  return std::format("{}{} h {} min", sign, minutes / 60U, minutes % 60U);
}

// `value` followed by `unit`, a space between them, but for degrees, whose
// sign stands against its number ("90°").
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
      return WritePrefixed(value, symbol, kBinaryPrefixes, 0, 1024.0);
    case UnitScaling::kTime:
      return WriteDuration(value);
    case UnitScaling::kFixed:
      return WriteIn(value, symbol);
  }
  UMBRA_UNREACHABLE("the switch names every scaling");
}

std::string FormatIn(double value, double factor, std::string_view unit) {
  return WriteIn(value / factor, unit);
}

// NOLINTNEXTLINE(umbra-unit-return): the text a fraction is written as.
std::string FormatPercentage(float share) {
  constexpr double kPercent = 100.0;
  return std::format("{} %",
                     WriteNumber(static_cast<double>(share) * kPercent));
}

}  // namespace umbra::core::quantity_format_internal
