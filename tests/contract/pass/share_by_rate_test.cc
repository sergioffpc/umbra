// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the share by rate (include/umbra/contract/pass/share_by_rate.h): how
// much of the work left a taker takes next. The devices of a render node and
// the render nodes of a run both size their zones by it. The tests count work
// in passes of image tiles, and make the rates up. They check that:
//
// - the share follows the rates: a taker's share is half of its part of the
//   work left, by its rate among the rates of all the takers;
// - two takers of one speed take the same;
// - a taker always gets at least one pass of an image tile, from which a zone
//   of one image tile is cut;
// - until every taker has a rate, the share is one part in 2N for N takers;
// - a taker alone takes all the work;
// - the work that a taker renders in a time follows from its rate, and rounds
//   as a share does.

#include "umbra/contract/pass/share_by_rate.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/zone_size.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::ImageTilePassTotal;
using std::chrono::milliseconds;

// The other takers, `count` of them, all with a rate, of `rate` passes of
// image tiles per second together.
OtherTakers Rated(std::uint32_t count, double rate) {
  return {.count = TakerCount(count),
          .rated = TakerCount(count),
          .rate_together = WorkRate(rate)};
}

// The share follows the rates. Of 220 passes of image tiles, a taker of 1000
// passes of image tiles per second beside one of 100 has a part of 10 in 11,
// which is 200, and takes half of it. The slow one's part is 20, and it takes
// 10.
TEST(ShareByRateTest, TheShareFollowsTheRates) {
  const ImageTilePassTotal left(220);
  EXPECT_EQ(ShareByRate(left, WorkRate(1000.0), Rated(1, 100.0)),
            ImageTilePassTotal(100));
  EXPECT_EQ(ShareByRate(left, WorkRate(100.0), Rated(1, 1000.0)),
            ImageTilePassTotal(10));
}

// The faster of two takers takes more, whatever is left. A share is a whole
// number of passes of image tiles, rounded up: of 7, a taker of three quarters
// of the rates takes ⌈7 × 3 / 8⌉ = 3, and the other ⌈7 / 8⌉ = 1.
TEST(ShareByRateTest, TheFasterTakerTakesMoreAndTheShareRoundsUp) {
  const ImageTilePassTotal left(7);
  EXPECT_EQ(ShareByRate(left, WorkRate(3.0), Rated(1, 1.0)),
            ImageTilePassTotal(3));
  EXPECT_EQ(ShareByRate(left, WorkRate(1.0), Rated(1, 3.0)),
            ImageTilePassTotal(1));
}

// Two takers of one speed take the same: half of a half each, 250 of 1000.
// Three of one speed take a sixth each.
TEST(ShareByRateTest, TwoTakersOfOneSpeedTakeTheSame) {
  const ImageTilePassTotal left(1000);
  EXPECT_EQ(ShareByRate(left, WorkRate(50.0), Rated(1, 50.0)),
            ImageTilePassTotal(250));
  EXPECT_EQ(ShareByRate(left, WorkRate(50.0), Rated(2, 100.0)),
            ImageTilePassTotal(167));
}

// A taker always gets at least one pass of an image tile: when its share is
// less than one, when one is left, and when none is. A zone cut by it holds
// one image tile.
TEST(ShareByRateTest, ATakerAlwaysGetsAtLeastOnePassOfAnImageTile) {
  const WorkRate slow(1.0);
  const OtherTakers fast = Rated(1, 1000.0);
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(5), slow, fast),
            ImageTilePassTotal(1));
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(1), slow, fast),
            ImageTilePassTotal(1));
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(0), slow, fast),
            ImageTilePassTotal(1));
  const ZoneLimit limit{.work = ShareByRate(ImageTilePassTotal(5), slow, fast)};
  EXPECT_EQ(limit.Of(base::quantity::ImageTileCount(5),
                     base::quantity::PassCount(64)),
            base::quantity::ImageTileCount(1));
}

// Until every taker has a rate, nobody knows the parts, and a taker takes one
// part in 2N of the work left, for N takers. Of 1000 and 2 takers, that is
// 250, and of 1000 and 4 takers, 125. It is so when another taker has no
// rate, and when the taker itself has none.
TEST(ShareByRateTest, TakesOnePartInTwoNUntilEveryTakerHasARate) {
  const ImageTilePassTotal left(1000);
  const OtherTakers one_unrated{.count = TakerCount(1),
                                .rated = TakerCount(0),
                                .rate_together = WorkRate()};
  EXPECT_EQ(ShareByRate(left, WorkRate(1000.0), one_unrated),
            ImageTilePassTotal(250));
  const OtherTakers one_of_three_unrated{.count = TakerCount(3),
                                         .rated = TakerCount(2),
                                         .rate_together = WorkRate(10.0)};
  EXPECT_EQ(ShareByRate(left, WorkRate(1000.0), one_of_three_unrated),
            ImageTilePassTotal(125));
  EXPECT_EQ(ShareByRate(left, std::nullopt, Rated(1, 100.0)),
            ImageTilePassTotal(250));
}

// A taker alone takes all the work, whatever is left, with a rate or without:
// nobody waits for it.
TEST(ShareByRateTest, ATakerAloneTakesAllTheWork) {
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(1000), WorkRate(50.0), {}),
            kAllWork);
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(0), std::nullopt, {}), kAllWork);
}

// A share that the rounding of the division leaves a hair above a whole
// number does not round up to the next. A taker of 1.1 beside one of 1.4 has
// 11 parts in 25 of the rates: of 100, half of its part is 22. The division
// gives 22.000000000000004, which is 22 and not 23.
TEST(ShareByRateTest, ARoundingErrorDoesNotRoundAShareUp) {
  EXPECT_EQ(ShareByRate(ImageTilePassTotal(100), WorkRate(1.1), Rated(1, 1.4)),
            ImageTilePassTotal(22));
}

// The rate of a taker is one over its time per pass of an image tile: 4 ms
// make 250 passes of image tiles per second. A taker with no time has no
// rate, and neither has one with a time of zero or less.
TEST(ShareByRateTest, TheRateIsOneOverTheTimeOfAPass) {
  const std::optional<WorkRate> rate = RateOf(milliseconds(4));
  ASSERT_TRUE(rate.has_value());
  EXPECT_DOUBLE_EQ(rate->Value(), 250.0);
  EXPECT_FALSE(RateOf(std::nullopt).has_value());
  EXPECT_FALSE(RateOf(milliseconds(0)).has_value());
  EXPECT_FALSE(RateOf(milliseconds(-1)).has_value());
}

// The work in a time is the rate times the time, rounded up to whole passes of
// image tiles: 400 per second render 2000 in 5 s, and 25.6 per second render
// 26 in 1 s. It is at least one pass of an image tile.
TEST(ShareByRateTest, TheWorkInATimeIsTheRateTimesTheTime) {
  EXPECT_EQ(WorkIn(WorkRate(400.0), std::chrono::seconds(5)),
            ImageTilePassTotal(2000));
  EXPECT_EQ(WorkIn(WorkRate(25.6), std::chrono::seconds(1)),
            ImageTilePassTotal(26));
  EXPECT_EQ(WorkIn(WorkRate(0.01), std::chrono::seconds(1)),
            ImageTilePassTotal(1));
}

}  // namespace
}  // namespace umbra::contract::pass
