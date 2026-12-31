// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks how the times of a run's frames are summed up in a few numbers and one
// line of blocks (apps/umbra/stats_spread.h). The times are few and simple, so
// the right answer can be worked out by hand. The tests check that:
// - the median is the middle time, or the mean of the two middle times;
// - the 95th percentile is taken by the nearest rank;
// - the sparkline draws a column per frame, from ▁ for the least to █ for
//   the most, and ▁ for times that are all equal;
// - a run of more frames than columns shares its columns, and a column draws
//   the most time of its frames.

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

// With an odd number of frames, one time is in the middle. The times come out
// of order, so the test also shows that they are sorted first.
TEST(StatsSpreadTest, TheMedianOfAnOddCountIsTheMiddleTime) {
  const Spread spread = SpreadOf(Times({3.0, 1.0, 2.0}));
  EXPECT_EQ(spread.median, Seconds(2.0));
  EXPECT_EQ(spread.least, Seconds(1.0));
  EXPECT_EQ(spread.most, Seconds(3.0));
}

// With an even number of frames, two times are in the middle, here 2 s and 3 s.
// The median is halfway between them.
TEST(StatsSpreadTest, TheMedianOfAnEvenCountIsTheMeanOfTheMiddleTimes) {
  EXPECT_EQ(SpreadOf(Times({4.0, 1.0, 2.0, 3.0})).median, Seconds(2.5));
}

// The 95th percentile is always the time of a frame, never one between two.
// With a single frame, it is that frame's.
TEST(StatsSpreadTest, The95thPercentileIsTakenByTheNearestRank) {
  std::vector<Seconds> times;
  for (int second = 1; second <= 20; ++second) {
    times.emplace_back(second);
  }
  // The 19th of 20 times, since 95% of 20 is 19.
  EXPECT_EQ(SpreadOf(times).percentile_95, Seconds(19.0));
  EXPECT_EQ(SpreadOf(Times({7.0})).percentile_95, Seconds(7.0));
}

// The height of a block follows the time. Eight times that grow in equal steps
// give the eight blocks in order. A slow frame between two quick ones stands
// out.
TEST(StatsSpreadTest, TheSparklineDrawsAColumnAFrameFromLeastToMost) {
  EXPECT_EQ(Sparkline(Times({1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0})),
            "▁▂▃▄▅▆▇█");
  EXPECT_EQ(Sparkline(Times({1.0, 8.0, 1.0})), "▁█▁");
}

// Times that are all equal have no range to divide by. They draw the lowest
// block.
TEST(StatsSpreadTest, TimesAllEqualDrawTheLowestBlock) {
  EXPECT_EQ(Sparkline(Times({2.0, 2.0, 2.0})), "▁▁▁");
}

// In a long run, a block stands for several frames, and one slow frame among
// them still shows. The run has three frames per column, all of 1 s but one of
// 9 s.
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
