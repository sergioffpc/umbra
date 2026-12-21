// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how a time spreads over a run's frames, and its sparkline
// (apps/umbra/stats_spread.h). The tests check that:
// - the median is the middle time, or the mean of the two middle times;
// - the 95th percentile is taken by the nearest rank;
// - the sparkline draws a column per frame, from ▁ for the least to █ for
//   the most, and ▁ for times all equal;
// - a run of more frames than columns folds them, and a column draws the
//   most time of its frames.

#include "stats_spread.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

#include "stats_fields.h"

namespace umbra::umbra {
namespace {

using ::umbra::stats::kSparklineColumns;
using ::umbra::stats::Seconds;
using ::umbra::stats::Sparkline;
using ::umbra::stats::Spread;
using ::umbra::stats::SpreadOf;

// The times of `seconds`, one per frame.
std::vector<Seconds> Times(std::initializer_list<double> seconds) {
  std::vector<Seconds> times;
  for (const double second : seconds) {
    times.emplace_back(second);
  }
  return times;
}

// The number of characters of `line`, each a block of three bytes.
std::size_t Columns(const std::string& line) { return line.size() / 3; }

TEST(StatsSpreadTest, TheMedianOfAnOddCountIsTheMiddleTime) {
  const Spread spread = SpreadOf(Times({3.0, 1.0, 2.0}));
  EXPECT_EQ(spread.median, Seconds(2.0));
  EXPECT_EQ(spread.least, Seconds(1.0));
  EXPECT_EQ(spread.most, Seconds(3.0));
}

TEST(StatsSpreadTest, TheMedianOfAnEvenCountIsTheMeanOfTheMiddleTimes) {
  EXPECT_EQ(SpreadOf(Times({4.0, 1.0, 2.0, 3.0})).median, Seconds(2.5));
}

TEST(StatsSpreadTest, The95thPercentileIsTakenByTheNearestRank) {
  std::vector<Seconds> times;
  for (int second = 1; second <= 20; ++second) {
    times.emplace_back(second);
  }
  // The 19th of 20 times, since 95% of 20 is 19.
  EXPECT_EQ(SpreadOf(times).percentile_95, Seconds(19.0));
  EXPECT_EQ(SpreadOf(Times({7.0})).percentile_95, Seconds(7.0));
}

TEST(StatsSpreadTest, TheSparklineDrawsAColumnAFrameFromLeastToMost) {
  EXPECT_EQ(Sparkline(Times({1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0})),
            "▁▂▃▄▅▆▇█");
  EXPECT_EQ(Sparkline(Times({1.0, 8.0, 1.0})), "▁█▁");
}

TEST(StatsSpreadTest, TimesAllEqualDrawTheLowestBlock) {
  EXPECT_EQ(Sparkline(Times({2.0, 2.0, 2.0})), "▁▁▁");
}

TEST(StatsSpreadTest, MoreFramesThanColumnsFoldAndKeepTheirSpike) {
  std::vector<Seconds> times(kSparklineColumns * 3, Seconds(1.0));
  times.at(100) = Seconds(9.0);
  const std::string line = Sparkline(times);
  EXPECT_EQ(Columns(line), kSparklineColumns);
  // Frame 100 falls in column 100 / 3 = 33, which draws it at the top.
  EXPECT_EQ(line.substr(33 * 3, 3), "█");
  EXPECT_EQ(line.substr(0, 3), "▁");
}

}  // namespace
}  // namespace umbra::umbra
