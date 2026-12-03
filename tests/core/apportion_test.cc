// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks Hamilton's method (include/umbra/core/apportion.h) on shares
// worked by hand: the seats add up to those handed out, the largest
// remainders get the seats left, a tie goes to the earlier part, and a
// whole of nothing gives no seat.

#include "umbra/core/apportion.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace umbra::core {
namespace {

using Seats = std::vector<std::uint64_t>;

TEST(ApportionTest, GivesTheSeatsLeftToTheLargestRemainders) {
  // 1/7, 2/7 and 4/7 of 100: 14.29, 28.57 and 57.14, rounded down to 14,
  // 28 and 57, the seat left going to 28.57's remainder.
  const Seats parts{1, 2, 4};
  EXPECT_EQ(Apportion(parts, 7, 100), (Seats{14, 29, 57}));
}

TEST(ApportionTest, GivesATieToTheEarlierPart) {
  const Seats parts{1, 1, 1};
  EXPECT_EQ(Apportion(parts, 3, 100), (Seats{34, 33, 33}));
}

TEST(ApportionTest, SharesOutAnyNumberOfSeats) {
  // A render node's 40% of the render split 3 to 1 between its devices.
  const Seats parts{3, 1};
  EXPECT_EQ(Apportion(parts, 4, 40), (Seats{30, 10}));
  const Seats thirds{1, 1, 1};
  EXPECT_EQ(Apportion(thirds, 3, 7), (Seats{3, 2, 2}));
}

TEST(ApportionTest, GivesNoSeatOfAWholeOfNothing) {
  const Seats parts{0, 0};
  EXPECT_EQ(Apportion(parts, 0, 100), (Seats{0, 0}));
}

TEST(ApportionTest, GivesFewerSeatsWhenThePartsFallShortOfTheWhole) {
  // Half of the whole is in no part: half of the seats go to none.
  const Seats parts{1, 1};
  EXPECT_EQ(Apportion(parts, 4, 100), (Seats{25, 25}));
}

}  // namespace
}  // namespace umbra::core
