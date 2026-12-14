// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the sequence of include/umbra/math/random.h: the same seed gives
// the same numbers, another seed others, and every number lies within the
// range asked for.

#include "umbra/math/random.h"

#include <gtest/gtest.h>

namespace umbra::math {
namespace {

TEST(RandomTest, GivesTheSameNumbersForTheSameSeed) {
  Random48 first(7);
  Random48 second(7);
  for (int draw = 0; draw < 16; ++draw) {
    EXPECT_EQ(first.Next(0.0, 1.0), second.Next(0.0, 1.0));
  }
}

TEST(RandomTest, GivesOtherNumbersForAnotherSeed) {
  Random48 first(7);
  Random48 second(8);
  EXPECT_NE(first.Next(0.0, 1.0), second.Next(0.0, 1.0));
}

TEST(RandomTest, StaysWithinItsRange) {
  Random48 random(1);
  for (int draw = 0; draw < 1000; ++draw) {
    const double number = random.Next(-2.0, 3.0);
    EXPECT_GE(number, -2.0);
    EXPECT_LT(number, 3.0);
  }
}

}  // namespace
}  // namespace umbra::math
