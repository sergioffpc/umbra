// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a quantity, a fraction, an index and a count are written for a person
// (docs/adr/0069-quantities-carry-their-unit.md, rule 11). This file gives each
// a std::formatter. So std::format("{}", distance) and every line of the log
// write a value with its unit.
//
// The problem. "10737418240" does not say what it counts, and nobody sees at a
// glance how much it is. "10 GiB" says both. So a value is written with its
// unit, scaled so that the number stays short.
//
// Prefixes. A prefix in front of a unit names a larger or a smaller one: a
// kilometer is 1000 meters. Each unit declares how it scales
// (include/umbra/base/quantity/quantity.h):
//
//   1 mm   10 km   2.5 µm      SI prefixes, a step of 1000
//   1.5 KiB   900 B   3 GiB    binary prefixes, a step of 1024
//   250 ms   1 min 30 s        the divisions of time: ns, µs, ms, s, then
//   2 h 5 min                  minutes and seconds, then hours and minutes
//   6500 K   550 nm   90°      no prefix at all
//
// Digits. A number has three significant digits, as many as a person compares
// at a glance: 1.23456 m is "1.23 m". It never has fewer digits than its whole
// part ("1023 B"). The zeros that end a decimal are dropped: "1.5 KiB", not
// "1.50 KiB".
//
// Durations. A duration's unit holds seconds. Below a minute, a duration takes
// an SI prefix of the second. From a minute, it is written in whole seconds.
// From an hour, it is written in whole minutes. FormatMinutesAndHours writes
// those last two forms. It also writes them for the durations of the
// diagnostics (include/umbra/base/diagnostic/number_format.h), so a duration of
// a minute or more reads the same everywhere.
//
// Angles. An angle is written in degrees, whatever unit holds it, since few
// people read radians. The degree sign follows the number with no space.
//
// A fixed unit. The values of a column compare at a glance only when all are in
// one unit. So a format may name the unit: std::format("{:MiB}", size) writes
// "1024 MiB" for a GiB. It must be a unit that the quantity's own scales to:
//
// - for SI or binary scaling, the unit's symbol under one of its prefixes;
// - for a duration, ns, µs, ms, s, min or h;
// - for a unit that takes no prefix, its symbol.
//
// Any other unit breaks an invariant. With a constant format string, it is a
// compile error. At run time, as with std::vformat, it aborts, since umbra
// throws no exception.
//
// Percentages. A fraction (include/umbra/base/quantity/fraction.h) is written
// as a percentage with three significant digits, and no space before its sign:
// "12.5%". Its format may fix the decimals and the width:
//
//   {:.0}    "15%"     no decimal: the percentage is rounded to a whole
//   {:.1}    "2.0%"    one decimal, kept when it is a zero
//   {:4.0}   "  5%"    at least four columns, aligned to the right
//
// A half rounds away from zero.
//
// Indices and counts. Both (include/umbra/base/quantity/index.h) are written as
// their numbers, with the format options of an integer.
//
// These formats are for people only. What programs read keeps raw numbers, with
// the unit in the key's name: JSON, reports for machines, the files, and what
// machines send each other. The header is host-only, since std::format is not
// on a GPU.

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Writes `time`, a duration of a minute or more, in minutes and hours:
//
// - below an hour, whole minutes and seconds ("1 min 12 s");
// - from an hour, whole hours and minutes ("2 h 5 min").
//
// The time is rounded to the last unit shown. 3599.6 s thus reads
// "1 h 0 min", never "60 min 0 s". A negative time keeps its sign.
[[nodiscard]] std::string FormatMinutesAndHours(
    std::chrono::duration<double> time);

}  // namespace umbra::base::quantity

namespace umbra::base::quantity::quantity_format_internal {

// The SI prefixes, from pico to tera. Each is 1000 times the one before.
inline constexpr std::array<std::string_view, 9> kSiPrefixes{
    "p", "n", "µ", "m", "", "k", "M", "G", "T",
};
// The index of no prefix in kSiPrefixes.
inline constexpr std::size_t kSiUnprefixed = 4;

// The binary prefixes, from none to exbi. Each is 1024 times the one
// before.
inline constexpr std::array<std::string_view, 7> kBinaryPrefixes{
    "", "Ki", "Mi", "Gi", "Ti", "Pi", "Ei",
};

// A unit of time a format may fix.
struct TimeUnit {
  // The unit's symbol, as a format names it.
  std::string_view symbol;
  // The unit's length in seconds. This table belongs to the formatter,
  // where time becomes text.
  // NOLINTNEXTLINE(custom-umbra-unit-field,custom-umbra-unit-time): its table.
  double seconds;
};

// The units of time a format may fix, shortest first.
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

// How many units of `symbol` one `unit` is, or 0 when `unit` is not
// `symbol` under one of `prefixes`. Each prefix is `step` times the one
// before. The prefix at index `unprefixed` is the empty one.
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

// How many units of `symbol`, scaled by `scaling`, one `unit` is. It is 0
// when a quantity of that unit cannot be written in `unit`.
[[nodiscard]] constexpr double UnitFactor(std::string_view unit,
                                          UnitScaling scaling,
                                          std::string_view symbol) {
  switch (scaling) {
    case UnitScaling::kSi:
      return PrefixedFactor(unit, symbol, kSiPrefixes, kSiUnprefixed, 1000.0);
    case UnitScaling::kBinary:
      return PrefixedFactor(unit, symbol, kBinaryPrefixes, 0,
                            static_cast<double>(kKiB.Value()));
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

// `value` written in `unit`, where one `unit` holds `factor` of the
// value's units.
[[nodiscard]] std::string FormatIn(double value, double factor,
                                   std::string_view unit);

// How a format writes a percentage.
struct PercentageFormat {
  // The decimals the format fixes. Without them, the percentage has three
  // significant digits.
  std::optional<int> decimals;
  // The least columns the text takes. A shorter text is aligned to the
  // right.
  std::size_t width = 0;
};

// The number that the digits of `text` write, or none when `text` holds
// anything else. No digit writes 0.
[[nodiscard]] constexpr std::optional<std::size_t> ParseDigits(
    std::string_view text) {
  constexpr std::size_t kBase = 10;
  std::size_t number = 0;
  for (const char digit : text) {
    if (digit < '0' || digit > '9') {
      return std::nullopt;
    }
    number = (number * kBase) + static_cast<std::size_t>(digit - '0');
  }
  return number;
}

// The format that `text` asks for: "[width][.decimals]". None when `text`
// is no such format.
[[nodiscard]] constexpr std::optional<PercentageFormat> ParsePercentageFormat(
    std::string_view text) {
  const std::size_t dot = text.find('.');
  const std::optional<std::size_t> width = ParseDigits(text.substr(0, dot));
  if (!width.has_value()) {
    return std::nullopt;
  }
  PercentageFormat format{.decimals = std::nullopt, .width = *width};
  if (dot != std::string_view::npos) {
    const std::string_view digits = text.substr(dot + 1);
    const std::optional<std::size_t> decimals = ParseDigits(digits);
    if (digits.empty() || !decimals.has_value()) {
      return std::nullopt;
    }
    format.decimals = static_cast<int>(*decimals);
  }
  return format;
}

// `fraction` as a percentage, as `format` says: "12.5%".
[[nodiscard]] std::string FormatPercentage(Fraction fraction,
                                           PercentageFormat format);

}  // namespace umbra::base::quantity::quantity_format_internal

// Writes a quantity with its unit, either scaled or in the unit its
// format fixes.
template <umbra::base::quantity::Unit U, typename Rep>
struct std::formatter<umbra::base::quantity::Quantity<U, Rep>, char> {
  // Reads the unit the format fixes, if any. That unit is the text before
  // the closing '}'.
  constexpr std::format_parse_context::iterator parse(
      std::format_parse_context& context) {
    const auto* const end = std::ranges::find(context, '}');
    fixed_ = std::string_view(context.begin(), end);
    if (!fixed_.empty()) {
      factor_ = umbra::base::quantity::quantity_format_internal::UnitFactor(
          fixed_, U::kScaling, U::kSymbol);
      UMBRA_ASSERT(factor_ > 0.0,
                   "a quantity's format fixes a unit its own scales to");
    }
    return end;
  }

  // Writes `quantity` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::Quantity<U, Rep> quantity,
                           Context& context) const {
    namespace internal = umbra::base::quantity::quantity_format_internal;
    const auto value = static_cast<double>(quantity.Value());
    const std::string text =
        fixed_.empty() ? internal::FormatScaled(value, U::kScaling, U::kSymbol)
                       : internal::FormatIn(value, factor_, fixed_);
    return std::ranges::copy(text, context.out()).out;
  }

 private:
  // The unit the format fixes, or empty to scale the value.
  std::string_view fixed_;
  // How many of the quantity's units one of `fixed_` holds.
  double factor_ = 1.0;
};

// Writes an angle in radians as the same angle in degrees, with the
// options of degrees.
template <std::floating_point Rep>
struct std::formatter<umbra::base::quantity::Radians<Rep>, char>
    : std::formatter<umbra::base::quantity::Degrees<Rep>, char> {
  // Writes `angle` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::Radians<Rep> angle,
                           Context& context) const {
    return std::formatter<umbra::base::quantity::Degrees<Rep>, char>::format(
        umbra::base::quantity::ToDegrees(angle), context);
  }
};

// Writes a fraction as a percentage. The format is "[width][.decimals]".
template <>
struct std::formatter<umbra::base::quantity::Fraction, char> {
  // Reads the width and the decimals the format fixes, if any.
  constexpr std::format_parse_context::iterator parse(
      std::format_parse_context& context) {
    namespace internal = umbra::base::quantity::quantity_format_internal;
    const auto* const end = std::ranges::find(context, '}');
    const std::optional<internal::PercentageFormat> format =
        internal::ParsePercentageFormat(std::string_view(context.begin(), end));
    UMBRA_ASSERT(format.has_value(),
                 "a fraction's format is a width, then a dot and decimals");
    format_ = *format;
    return end;
  }

  // Writes `fraction` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::Fraction fraction,
                           Context& context) const {
    const std::string text =
        umbra::base::quantity::quantity_format_internal::FormatPercentage(
            fraction, format_);
    return std::ranges::copy(text, context.out()).out;
  }

 private:
  // The decimals and the width the format fixes.
  umbra::base::quantity::quantity_format_internal::PercentageFormat format_;
};

// Writes an index as its number, with the options of an integer.
template <typename Tag>
struct std::formatter<umbra::base::quantity::Index<Tag>, char>
    : std::formatter<typename Tag::Rep, char> {
  // Writes `index` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::Index<Tag> index,
                           Context& context) const {
    return std::formatter<typename Tag::Rep, char>::format(index.Value(),
                                                           context);
  }
};

// Writes a count as its number, with the options of an integer.
template <typename Tag>
struct std::formatter<umbra::base::quantity::Count<Tag>, char>
    : std::formatter<typename Tag::Rep, char> {
  // Writes `count` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::Count<Tag> count,
                           Context& context) const {
    return std::formatter<typename Tag::Rep, char>::format(count.Value(),
                                                           context);
  }
};

UMBRA_ASSUME_NONNULL_END
