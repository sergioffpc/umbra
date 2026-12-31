// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the method of largest remainders, which rounds shares so that they
// still add up (include/umbra/base/quantity/apportion.h), on shares worked by
// hand. A seat is one of the units that the method gives out. The tests check
// four properties:
//
// - The seats add up to those handed out.
// - The seats left after the rounding go to the largest remainders.
// - A tie goes to the earlier part.
// - When the whole is 0, no part gets a seat.

#include "umbra/base/quantity/apportion.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace umbra::base::quantity {
namespace {

using Seats = std::vector<std::uint64_t>;

// The seats left go to the largest remainders. 1/7, 2/7 and 4/7 of 100
// are 14.29, 28.57 and 57.14. They round down to 14, 28 and 57. The seat
// left goes to 28.57, whose remainder is the largest.
TEST(ApportionTest, GivesTheSeatsLeftToTheLargestRemainders) {
  const Seats parts{1, 2, 4};
  EXPECT_EQ(Apportion(parts, 7, 100), (Seats{14, 29, 57}));
}

// A tie goes to the earlier part. Three thirds of 100 round down to 33
// each, and the seat left goes to the first.
TEST(ApportionTest, GivesATieToTheEarlierPart) {
  const Seats parts{1, 1, 1};
  EXPECT_EQ(Apportion(parts, 3, 100), (Seats{34, 33, 33}));
}

// Any number of seats shares out, not only 100. A render node's 40% of the
// render splits 3 to 1 between its devices. Three thirds of 7 seats give
// 3, 2 and 2.
TEST(ApportionTest, SharesOutAnyNumberOfSeats) {
  const Seats parts{3, 1};
  EXPECT_EQ(Apportion(parts, 4, 40), (Seats{30, 10}));
  const Seats thirds{1, 1, 1};
  EXPECT_EQ(Apportion(thirds, 3, 7), (Seats{3, 2, 2}));
}

// A whole of 0 gives no seat: two empty parts of 0 get 0 each.
TEST(ApportionTest, GivesNoSeatOfAWholeOfNothing) {
  const Seats parts{0, 0};
  EXPECT_EQ(Apportion(parts, 0, 100), (Seats{0, 0}));
}

// Parts that fall short of the whole get fewer seats than handed out. Half
// of the whole is in no part, so half of the seats go to no part.
TEST(ApportionTest, GivesFewerSeatsWhenThePartsFallShortOfTheWhole) {
  const Seats parts{1, 1};
  EXPECT_EQ(Apportion(parts, 4, 100), (Seats{25, 25}));
}

}  // namespace
}  // namespace umbra::base::quantity
