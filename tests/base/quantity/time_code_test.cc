// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/time_code.h on values worked by hand:
//
// - a time code holds its number, orders, and is written as that number;
// - two time codes subtract into an interval, and a time code steps by one;
// - a rate of time codes per second times a duration is an interval.

#include "umbra/base/quantity/time_code.h"

#include <gtest/gtest.h>

#include <chrono>
#include <format>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// A raw number is not a time code, nor a rate, and neither is a raw number.
static_assert(!std::is_convertible_v<double, TimeCode>);
static_assert(!std::is_convertible_v<TimeCode, double>);
static_assert(!std::is_convertible_v<double, TimeCodesPerSecond>);

// A time code is a point of the stage's timeline, and an interval the
// distance between two. Neither is made from the other.
static_assert(!std::is_constructible_v<TimeCode, TimeCodeInterval>);
static_assert(!std::is_constructible_v<TimeCodeInterval, TimeCode>);

// A time code holds the number it is made from, and a default one is 0.
// Time codes order along the timeline: 12 comes before 12.5.
TEST(TimeCodeTest, HoldsAndOrders) {
  EXPECT_EQ(TimeCode(12.5).Value(), 12.5);
  EXPECT_EQ(TimeCode().Value(), 0.0);
  EXPECT_LT(TimeCode(12.0), TimeCode(12.5));
  EXPECT_EQ(TimeCode(12.0), TimeCode(12.0));
}

// The difference of two time codes is the interval between them: 14.5 lies
// 2.5 time codes after 12. A time code plus an interval is a time code.
TEST(TimeCodeTest, SubtractsIntoAnInterval) {
  const TimeCodeInterval gap = TimeCode(14.5) - TimeCode(12.0);
  EXPECT_EQ(gap.Value(), 2.5);
  EXPECT_EQ(TimeCode(12.0) + gap, TimeCode(14.5));
  EXPECT_EQ(TimeCode(14.5) - gap, TimeCode(12.0));
}

// A time code is written as its number, the way a frame is named: "12",
// or "12.5" between two frames. It takes the format options of a double.
TEST(TimeCodeTest, IsWrittenAsItsNumber) {
  EXPECT_EQ(std::format("{}", TimeCode(12.0)), "12");
  EXPECT_EQ(std::format("{}", TimeCode(12.5)), "12.5");
  EXPECT_EQ(std::format("{:.2f}", TimeCode(-3.0)), "-3.00");
}

// A time code is never written with an exponent, however large or small it is.
// The shortest text of the double 100000 is "1e+05", and that of 0.00005 is
// "5e-05". A time code writes all its digits instead. Negative zero is 0.
TEST(TimeCodeTest, IsWrittenWithoutAnExponent) {
  EXPECT_EQ(std::format("{}", TimeCode(100000.0)), "100000");
  EXPECT_EQ(std::format("{}", TimeCode(-100000.0)), "-100000");
  EXPECT_EQ(std::format("{}", TimeCode(1e20)), "100000000000000000000");
  EXPECT_EQ(std::format("{}", TimeCode(0.00005)), "0.00005");
  EXPECT_EQ(std::format("{}", TimeCode(0.000015)), "0.000015");
  EXPECT_EQ(std::format("{}", TimeCode(-0.0)), "0");
}

// The distance between two time codes has the same text as a time code of its
// number, so a step reads as the frames do.
TEST(TimeCodeTest, GivesAnIntervalTheSameText) {
  EXPECT_EQ(DecimalText(TimeCodeInterval(0.5)), "0.5");
  EXPECT_EQ(DecimalText(TimeCodeInterval(100000.0)), "100000");
  EXPECT_EQ(DecimalText(TimeCodeInterval(0.00005)), "0.00005");
}

// A stage that counts 24 time codes per second spans 12 of them in half a
// second, and 36 in 1500 ms.
TEST(TimeCodesPerSecondTest, TimesADurationIsAnInterval) {
  const TimeCodesPerSecond rate(24.0);
  EXPECT_EQ(rate.Value(), 24.0);
  EXPECT_EQ((rate * std::chrono::duration<double>(0.5)).Value(), 12.0);
  EXPECT_EQ((rate * std::chrono::milliseconds(1500)).Value(), 36.0);
}

// Rates compare as their numbers do: 24 is below 30.
TEST(TimeCodesPerSecondTest, Compares) {
  EXPECT_LT(TimeCodesPerSecond(24.0), TimeCodesPerSecond(30.0));
  EXPECT_EQ(TimeCodesPerSecond(), TimeCodesPerSecond(0.0));
}

}  // namespace
}  // namespace umbra::base::quantity
