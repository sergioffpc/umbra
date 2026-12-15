// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a quantity, a fraction, an index and a count are written for a
// person (docs/adr/0069-quantities-carry-their-unit.md, rule 11): a
// std::formatter for each, so that std::format("{}", distance) and every
// line of the log write a value with its unit, scaled to be read at a
// glance. Host-only, since std::format is not on a GPU.
//
// A quantity is scaled as its unit declares (include/umbra/core/quantity.h):
//
//   1 mm   10 km   2.5 µm      SI prefixes, a step of 1000
//   1.5 KiB   900 B   3 GiB    binary prefixes, a step of 1024
//   250 ms   1 min 30 s        the divisions of time: ns, µs, ms, s, then
//   2 h 5 min                  minutes and seconds, then hours and minutes
//   6500 K   550 nm   90°      no prefix at all
//
// A number has three significant digits, as many as a person compares at a
// glance, and never fewer than the digits of its whole part ("1023 B"); the
// zeros that end a decimal are left out ("1.5 KiB", not "1.50 KiB"). Below
// a minute, a duration takes an SI prefix of the second; from a minute, it
// is written in whole seconds, and from an hour in whole minutes. A unit of
// time divisions holds seconds. An angle is written in degrees, whatever it
// holds, since few people read radians, and its sign follows the number at
// once.
//
// A column of values that must align fixes its unit in the format:
// std::format("{:MiB}", size) writes "1024 MiB" for a GiB. The unit is
// one the quantity's own scales to (a prefix of its symbol, or ns, µs, ms,
// s, min and h for a duration); any other is a broken invariant, and a
// compile error when the format string is a constant; at run time, as
// with std::vformat, it aborts, since umbra throws no exception.
//
// A fraction (include/umbra/core/fraction.h) is written as a percentage,
// with three significant digits ("12.5 %"); an index and a count
// (include/umbra/core/index.h) as their numbers, with the format options
// of an integer's.
//
// What programs read, JSON, reports for machines, the wire and the files,
// keeps raw numbers, with the unit in the key's name; these are for people
// only.

#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <format>
#include <string>
#include <string_view>

#include "umbra/core/fraction.h"
#include "umbra/core/index.h"
#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::core::quantity_format_internal {

// The SI prefixes, from pico to tera, each 1000 times the one before.
inline constexpr std::array<std::string_view, 9> kSiPrefixes{
    "p", "n", "µ", "m", "", "k", "M", "G", "T",
};
// The index of no prefix in kSiPrefixes.
inline constexpr std::size_t kSiUnprefixed = 4;

// The binary prefixes, from none to exbi, each 1024 times the one before.
inline constexpr std::array<std::string_view, 7> kBinaryPrefixes{
    "", "Ki", "Mi", "Gi", "Ti", "Pi", "Ei",
};

// A unit of time a format may fix.
struct TimeUnit {
  // Its symbol, as a format names it.
  std::string_view symbol;
  // Its length, in seconds: the formatter's own table, where time becomes
  // text.
  // NOLINTNEXTLINE(umbra-unit-field): the formatter's table of time.
  double seconds;
};

// The units of time a format may fix, from the shortest.
inline constexpr std::array<TimeUnit, 6> kTimeUnits{
    {
        {.symbol = "ns", .seconds = 1e-9},
        {.symbol = "µs", .seconds = 1e-6},
        {.symbol = "ms", .seconds = 1e-3},
        {.symbol = "s", .seconds = 1.0},
        {.symbol = "min", .seconds = 60.0},
        {.symbol = "h", .seconds = 3600.0},
    },
};

// How many units of `symbol` one `unit` is, when `unit` is `symbol` under
// one of `prefixes`, each `step` times the one before and the one at
// `unprefixed` being none; 0 when it is under none of them.
template <std::size_t N>
[[nodiscard]] constexpr double PrefixedFactor(
    std::string_view unit, std::string_view symbol,
    const std::array<std::string_view, N>& prefixes, std::size_t unprefixed,
    double step) {
  double factor = 1.0;
  for (std::size_t below = 0; below < unprefixed; ++below) {
    factor /= step;
  }
  for (const std::string_view prefix : prefixes) {
    if (unit.size() == prefix.size() + symbol.size() &&
        unit.starts_with(prefix) && unit.ends_with(symbol)) {
      return factor;
    }
    factor *= step;
  }
  return 0.0;
}

// How many units of `symbol`, scaled by `scaling`, one `unit` is; 0 when a
// quantity of that unit is not written in `unit`.
[[nodiscard]] constexpr double UnitFactor(std::string_view unit,
                                          UnitScaling scaling,
                                          std::string_view symbol) {
  switch (scaling) {
    case UnitScaling::kSi:
      return PrefixedFactor(unit, symbol, kSiPrefixes, kSiUnprefixed, 1000.0);
    case UnitScaling::kBinary:
      return PrefixedFactor(unit, symbol, kBinaryPrefixes, 0, 1024.0);
    case UnitScaling::kTime: {
      const auto* const found =
          std::ranges::find(kTimeUnits, unit, &TimeUnit::symbol);
      return found == kTimeUnits.end() ? 0.0 : found->seconds;
    }
    case UnitScaling::kFixed:
      return unit == symbol ? 1.0 : 0.0;
  }
  UMBRA_UNREACHABLE("the switch names every scaling");
}

// `value`, in the unit `symbol`, scaled as `scaling` says, with its unit.
[[nodiscard]] std::string FormatScaled(double value, UnitScaling scaling,
                                       std::string_view symbol);

// `value`, in units of which one `unit` holds `factor`, written in `unit`.
[[nodiscard]] std::string FormatIn(double value, double factor,
                                   std::string_view unit);

// `share` as a percentage: "12.5 %".
// NOLINTNEXTLINE(umbra-unit-return): the text a fraction is written as.
[[nodiscard]] std::string FormatPercentage(float share);

}  // namespace umbra::core::quantity_format_internal

// A quantity with its unit, scaled, or in the unit its format fixes.
template <umbra::core::Unit U, typename Rep>
struct std::formatter<umbra::core::Quantity<U, Rep>, char> {
  // Reads the unit the format fixes, if any: what stands before its '}'.
  constexpr std::format_parse_context::iterator parse(
      std::format_parse_context& context) {
    const auto* const end = std::ranges::find(context, '}');
    fixed_ = std::string_view(context.begin(), end);
    if (!fixed_.empty()) {
      factor_ = umbra::core::quantity_format_internal::UnitFactor(
          fixed_, U::kScaling, U::kSymbol);
      UMBRA_ASSERT(factor_ > 0.0,
                   "a quantity's format fixes a unit its own scales to");
    }
    return end;
  }

  // Writes `quantity` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::core::Quantity<U, Rep> quantity,
                           Context& context) const {
    namespace internal = umbra::core::quantity_format_internal;
    const auto value = static_cast<double>(quantity.Value());
    const std::string text =
        fixed_.empty() ? internal::FormatScaled(value, U::kScaling, U::kSymbol)
                       : internal::FormatIn(value, factor_, fixed_);
    return std::ranges::copy(text, context.out()).out;
  }

 private:
  // The unit the format fixes; empty to scale the value.
  std::string_view fixed_;
  // How many of the quantity's units one of `fixed_` holds.
  double factor_ = 1.0;
};

// An angle in radians as the same angle in degrees, with its options.
template <std::floating_point Rep>
struct std::formatter<umbra::core::Radians<Rep>, char>
    : std::formatter<umbra::core::Degrees<Rep>, char> {
  // Writes `angle` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::core::Radians<Rep> angle,
                           Context& context) const {
    return std::formatter<umbra::core::Degrees<Rep>, char>::format(
        umbra::core::ToDegrees(angle), context);
  }
};

// A fraction as a percentage.
template <>
struct std::formatter<umbra::core::Fraction, char> {
  // Takes no option.
  static constexpr std::format_parse_context::iterator parse(
      std::format_parse_context& context) {
    return context.begin();
  }

  // Writes `fraction` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::core::Fraction fraction,
                           Context& context) const {
    const std::string text =
        umbra::core::quantity_format_internal::FormatPercentage(
            fraction.Value());
    return std::ranges::copy(text, context.out()).out;
  }
};

// An index as its number, with an integer's options.
template <typename Tag>
struct std::formatter<umbra::core::Index<Tag>, char>
    : std::formatter<typename Tag::Rep, char> {
  // Writes `index` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::core::Index<Tag> index,
                           Context& context) const {
    return std::formatter<typename Tag::Rep, char>::format(index.Value(),
                                                           context);
  }
};

// A count as its number, with an integer's options.
template <typename Tag>
struct std::formatter<umbra::core::Count<Tag>, char>
    : std::formatter<typename Tag::Rep, char> {
  // Writes `count` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::core::Count<Tag> count,
                           Context& context) const {
    return std::formatter<typename Tag::Rep, char>::format(count.Value(),
                                                           context);
  }
};

UMBRA_ASSUME_NONNULL_END
