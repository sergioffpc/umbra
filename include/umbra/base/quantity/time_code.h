// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Time codes, the positions on the timeline of a scene, and how fast they pass
// (docs/adr/0069-quantities-carry-their-unit.md, rule 6). This file owns the
// three types that hold them.
//
// What a time code is. A stage is a scene as USD, its file format, describes
// it. A stage may be animated, so it has a timeline. A time code is a position
// on that timeline: a number such as 101, or 101.5. What is animated has a
// value at each time code. The stage also says how many time codes pass in one
// second, such as 24.
//
// What a time code is not. It is not a time in seconds: at 24 time codes per
// second, 48 of them take 2 seconds. Nor is it the number of a frame in a run.
// A run numbers its frames from 0, and may render only some of the time codes:
//
//   time code   101   102   103   104   105
//              ──┼─────┼─────┼─────┼─────┼──▶ timeline
//   frame        0           1           2
//
// The solution. As plain numbers, a time code, a distance between two of them,
// a rate and a number of seconds would all mix unseen. So each has a type:
//
// - TimeCode is a position on the timeline.
// - TimeCodeInterval is the distance between two positions, in time codes.
// - TimeCodesPerSecond is how many time codes pass in a second.
//
// Two time codes do not add, since their sum depends on where the timeline
// starts. Their difference is an interval, and so is a rate times a duration:
//
//   TimeCode first(101.0);
//   TimeCode last(105.0);
//   last - first                        // an interval: 4 time codes
//   first + last                        // does not compile
//   TimeCodesPerSecond rate(24.0);
//   rate * std::chrono::seconds(2)      // an interval: 48 time codes
//
// Raw numbers. The constructors make each type from a raw number, at a
// boundary: OpenUSD, the command line, the files and what machines send each
// other. Value() reads the number back there.
//
// The text of a time code. umbra names the files of a frame by its time code,
// and a message names the frame the same way: "12" or "12.5". The text is the
// shortest decimal that reads back to the same number, without an exponent. By
// default, C++ writes a double in whichever form is shorter, so 100000 would be
// "1e+05", and nobody looks for frame 100000 under that name. DecimalText gives
// the text, and std::format("{}", time_code) writes it.
//
// This header is host-only, since std::chrono and std::format are not on a GPU.

#pragma once

#include <algorithm>
#include <chrono>
#include <compare>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::quantity {

// Time codes are the unit of a distance along a stage's timeline.
struct TimeCodeStep {
  static constexpr UnitScaling kScaling = UnitScaling::kFixed;
  static constexpr std::string_view kSymbol = "time codes";
};

// The distance between two time codes, in time codes. It is negative when
// the second lies before the first.
using TimeCodeInterval = Quantity<TimeCodeStep, double>;

// A point of a stage's timeline. Time codes compare, and order along the
// timeline. A default time code is 0.
class TimeCode {
 public:
  constexpr TimeCode() = default;

  // The time code `value`. A raw number at a boundary becomes a time code
  // here, and never implicitly.
  constexpr explicit TimeCode(double value) : value_(value) {}

  // The raw number, for a boundary to hand over.
  [[nodiscard]] constexpr double Value() const { return value_; }

  // The interval from `rhs` to `lhs`.
  [[nodiscard]] friend constexpr TimeCodeInterval operator-(TimeCode lhs,
                                                            TimeCode rhs) {
    return TimeCodeInterval(lhs.value_ - rhs.value_);
  }

  // The time code `interval` after `time_code`.
  [[nodiscard]] friend constexpr TimeCode operator+(TimeCode time_code,
                                                    TimeCodeInterval interval) {
    return TimeCode(time_code.value_ + interval.Value());
  }

  // The time code `interval` before `time_code`.
  [[nodiscard]] friend constexpr TimeCode operator-(TimeCode time_code,
                                                    TimeCodeInterval interval) {
    return TimeCode(time_code.value_ - interval.Value());
  }

  // Two time codes are equal when their numbers are.
  [[nodiscard]] friend constexpr bool operator==(TimeCode lhs,
                                                 TimeCode rhs) = default;

  // Time codes order as their numbers do. A NaN is unordered, as in a
  // double.
  [[nodiscard]] friend constexpr auto operator<=>(TimeCode lhs,
                                                  TimeCode rhs) = default;

 private:
  // The point of the timeline.
  double value_{};
};

// The text of `time_code`: the shortest decimal that reads back to the same
// number, without an exponent ("12", "12.5", "100000", "0.00005"). Negative
// zero gives "0".
[[nodiscard]] std::string DecimalText(TimeCode time_code);

// The number of `interval`, without its unit, written as a time code is.
[[nodiscard]] std::string DecimalText(TimeCodeInterval interval);

// How many time codes of a stage pass in one second: the stage's
// timeCodesPerSecond. A stage authored at one time code per frame holds its
// frame rate here.
class TimeCodesPerSecond {
 public:
  constexpr TimeCodesPerSecond() = default;

  // The rate of `value` time codes each second. A raw number at a boundary
  // becomes a rate here, and never implicitly.
  constexpr explicit TimeCodesPerSecond(double value) : value_(value) {}

  // The raw number of time codes per second, for a boundary to hand over.
  [[nodiscard]] constexpr double Value() const { return value_; }

  // The time codes that pass at `rate` during `time`.
  [[nodiscard]] friend constexpr TimeCodeInterval operator*(
      TimeCodesPerSecond rate, std::chrono::duration<double> time) {
    return TimeCodeInterval(rate.value_ * time.count());
  }

  // Two rates are equal when their numbers are.
  [[nodiscard]] friend constexpr bool operator==(
      TimeCodesPerSecond lhs, TimeCodesPerSecond rhs) = default;

  // Rates order as their numbers do.
  [[nodiscard]] friend constexpr auto operator<=>(
      TimeCodesPerSecond lhs, TimeCodesPerSecond rhs) = default;

 private:
  // The time codes per second.
  double value_{};
};

}  // namespace umbra::base::quantity

// Writes a time code as its number: "{}" as DecimalText does, and with options
// as a double takes them ("{:04.0f}").
template <>
struct std::formatter<umbra::base::quantity::TimeCode, char>
    : std::formatter<double, char> {
  // Reads the options, if there are any.
  constexpr auto parse(std::format_parse_context& context) {
    if (context.begin() == context.end() || *context.begin() == '}') {
      return context.begin();
    }
    style_ = Style::kOptions;
    return std::formatter<double, char>::parse(context);
  }

  // Writes `time_code` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::TimeCode time_code,
                           Context& context) const {
    if (style_ == Style::kDecimal) {
      return std::ranges::copy(umbra::base::quantity::DecimalText(time_code),
                               context.out())
          .out;
    }
    return std::formatter<double, char>::format(time_code.Value(), context);
  }

 private:
  // How the time code is written.
  enum class Style : std::uint8_t {
    // As DecimalText writes it.
    kDecimal,
    // As a double with the options that parse read.
    kOptions,
  };
  // See parse.
  Style style_ = Style::kDecimal;
};

UMBRA_ASSUME_NONNULL_END
