// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A stage's time codes, and how fast they pass
// (docs/adr/0069-quantities-carry-their-unit.md, rule 6). This file owns
// the three types that hold them.
//
// A USD stage has a timeline of its own. A time code is a point of that
// timeline, a double. An animated attribute has a value at each time code.
// The stage says how many time codes pass in a second. So a time code is
// not a time in seconds. It is not a frame's number in a run either: a run
// that renders the time codes 101, 103 and 105 numbers its frames 0, 1
// and 2.
//
// As raw doubles, a time code, an interval of time codes, a rate and a
// number of seconds all mix unseen. As types they do not:
//
//   TimeCode first(101.0);
//   TimeCode last(105.0);
//   last - first                        // an interval: 4 time codes
//   first + last                        // does not compile
//   TimeCodesPerSecond rate(24.0);
//   rate * std::chrono::seconds(2)      // an interval: 48 time codes
//
// A time code differs from an interval as a point differs from a vector
// (include/umbra/base/math/values.h). Two time codes do not add, since
// their sum depends on where the timeline starts.
//
// The explicit constructors make each from a raw number, at a boundary:
// OpenUSD, the command line, the wire and the files. Value() reads the
// number back there.
//
// A time code is written as its number, "12" or "12.5", the way umbra
// names a frame's files. The file is host-only, since std::chrono and
// std::format are not on a GPU.

#pragma once

#include <chrono>
#include <compare>
#include <format>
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

// Writes a time code as its number, with the options of a double.
template <>
struct std::formatter<umbra::base::quantity::TimeCode, char>
    : std::formatter<double, char> {
  // Writes `time_code` into the context's output.
  template <typename Context>
  Context::iterator format(umbra::base::quantity::TimeCode time_code,
                           Context& context) const {
    return std::formatter<double, char>::format(time_code.Value(), context);
  }
};

UMBRA_ASSUME_NONNULL_END
