// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the durations of include/umbra/base/diagnostic/number_format.h on
// values worked by hand. A duration takes the first form whose rounded
// value stays below the next unit:
//
// - below a second, whole milliseconds;
// - below a minute, seconds with two decimals;
// - below an hour, minutes and whole seconds;
// - from an hour, hours and whole minutes.
//
// From a minute on, the text is the one the formatter of quantities writes
// (include/umbra/base/quantity/quantity_format.h).

#include "umbra/base/diagnostic/number_format.h"

#include <gtest/gtest.h>

#include <chrono>

#include "umbra/base/quantity/quantity_format.h"

namespace umbra::base::diagnostic {
namespace {

using Seconds = std::chrono::duration<double>;

// Below a second, a duration is whole milliseconds: 0.8451 s is "845 ms".
TEST(FormatDurationTest, WritesMillisecondsBelowASecond) {
  EXPECT_EQ(FormatDuration(Seconds(0.8451)), "845 ms");
  EXPECT_EQ(FormatDuration(Seconds(0.0)), "0 ms");
  EXPECT_EQ(FormatDuration(std::chrono::microseconds(1400)), "1 ms");
}

// Below a minute, a duration is seconds with two decimals: 2.314 s is
// "2.31 s". 999.6 ms rounds to a whole second, written "1.00 s" and never
// "1000 ms".
TEST(FormatDurationTest, WritesSecondsBelowAMinute) {
  EXPECT_EQ(FormatDuration(Seconds(2.314)), "2.31 s");
  EXPECT_EQ(FormatDuration(Seconds(0.9996)), "1.00 s");
  EXPECT_EQ(FormatDuration(Seconds(59.99)), "59.99 s");
}

// Below an hour, a duration is minutes and whole seconds: 72.4 s is
// "1 min 12 s". 59.996 s rounds to a whole minute, "1 min 0 s".
TEST(FormatDurationTest, WritesMinutesBelowAnHour) {
  EXPECT_EQ(FormatDuration(Seconds(72.4)), "1 min 12 s");
  EXPECT_EQ(FormatDuration(Seconds(59.996)), "1 min 0 s");
  EXPECT_EQ(FormatDuration(Seconds(3599.4)), "59 min 59 s");
}

// From an hour, a duration is hours and whole minutes: 7500 s is
// "2 h 5 min". 3599.6 s rounds to a whole hour, "1 h 0 min".
TEST(FormatDurationTest, WritesHoursFromAnHour) {
  EXPECT_EQ(FormatDuration(Seconds(7500.0)), "2 h 5 min");
  EXPECT_EQ(FormatDuration(Seconds(3599.6)), "1 h 0 min");
  EXPECT_EQ(FormatDuration(std::chrono::hours(30)), "30 h 0 min");
}

// A negative duration is shown as zero.
TEST(FormatDurationTest, ShowsANegativeDurationAsZero) {
  EXPECT_EQ(FormatDuration(Seconds(-3.0)), "0 ms");
}

// From a minute on, a duration reads the same in a line of the diagnostics
// and as a quantity: both come from quantity::FormatMinutesAndHours.
TEST(FormatDurationTest, SharesItsMinutesAndHoursWithQuantities) {
  for (const double seconds : {60.0, 72.4, 3599.6, 7500.0, 108000.0}) {
    EXPECT_EQ(FormatDuration(Seconds(seconds)),
              quantity::FormatMinutesAndHours(Seconds(seconds)))
        << seconds << " s";
  }
}

}  // namespace
}  // namespace umbra::base::diagnostic
