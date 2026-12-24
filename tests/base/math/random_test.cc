// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the sequence of pseudo-random numbers of
// include/umbra/base/math/random.h. The same seed gives the same numbers, and
// another seed gives others. Every number lies within the range asked for.

#include "umbra/base/math/random.h"

#include <gtest/gtest.h>

namespace umbra::base::math {
namespace {

// The sequence is a function of its seed. Two sequences seeded with 7 give
// the same 16 numbers.
TEST(RandomTest, GivesTheSameNumbersForTheSameSeed) {
  Random48 first(7);
  Random48 second(7);
  for (int draw = 0; draw < 16; ++draw) {
    EXPECT_EQ(first.Next(0.0, 1.0), second.Next(0.0, 1.0));
  }
}

// Another seed gives another sequence. Seeds 7 and 8 differ in their
// first number.
TEST(RandomTest, GivesOtherNumbersForAnotherSeed) {
  Random48 first(7);
  Random48 second(8);
  EXPECT_NE(first.Next(0.0, 1.0), second.Next(0.0, 1.0));
}

// Every number lies in the half-open range asked for. 1000 draws from
// [−2, 3) all fall inside it.
TEST(RandomTest, StaysWithinItsRange) {
  Random48 random(1);
  for (int draw = 0; draw < 1000; ++draw) {
    const double number = random.Next(-2.0, 3.0);
    EXPECT_GE(number, -2.0);
    EXPECT_LT(number, 3.0);
  }
}

}  // namespace
}  // namespace umbra::base::math
