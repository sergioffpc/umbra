// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a run's time limit is read from --time-limit
// (include/umbra/coordinator/time_limit.h): whole numbers of hours,
// minutes and seconds, in that order, each with its unit.

#include "umbra/coordinator/time_limit.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

#include "umbra/core/error.h"

namespace umbra::coordinator {
namespace {

using std::chrono::hours;
using std::chrono::minutes;
using std::chrono::seconds;

TEST(ParseTimeLimitTest, ReadsEachUnitAlone) {
  EXPECT_EQ(ParseTimeLimit("90s"), seconds(90));
  EXPECT_EQ(ParseTimeLimit("45m"), minutes(45));
  EXPECT_EQ(ParseTimeLimit("8h"), hours(8));
}

TEST(ParseTimeLimitTest, AddsUnitsGivenFromHoursToSeconds) {
  EXPECT_EQ(ParseTimeLimit("1h30m"), minutes(90));
  EXPECT_EQ(ParseTimeLimit("2h15m30s"), hours(2) + minutes(15) + seconds(30));
  EXPECT_EQ(ParseTimeLimit("1m5s"), seconds(65));
}

TEST(ParseTimeLimitTest, RefusesWhatIsNotALimit) {
  for (const std::string_view text :
       {"", "90", "s", "1.5h", "-1h", "+1h", "1h ", " 1h", "1d", "1h1h",
        "30m1h", "0s", "0h0m", "1H", "h1", "99999999999999999999s"}) {
    const auto limit = ParseTimeLimit(text);
    ASSERT_FALSE(limit.has_value()) << text;
    EXPECT_EQ(limit.error().code(), core::ErrorCode::kInvalidArgument) << text;
    EXPECT_NE(limit.error().message().find("--time-limit"), std::string::npos)
        << limit.error().message();
  }
}

}  // namespace
}  // namespace umbra::coordinator
