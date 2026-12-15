// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/core/fraction.h: a fraction is a float within
// [0, 1], taken from no raw number implicitly, and a debug build aborts on
// one outside that range, a NaN among them.

#include "umbra/core/fraction.h"

#include <gtest/gtest.h>

#include <limits>
#include <type_traits>

namespace umbra::core {
namespace {

// A raw number is no fraction, and a fraction no raw number.
static_assert(!std::is_convertible_v<float, Fraction>);
static_assert(!std::is_convertible_v<Fraction, float>);
static_assert(sizeof(Fraction) == sizeof(float));

TEST(FractionTest, HoldsItsShare) {
  EXPECT_EQ(Fraction(0.25F).Value(), 0.25F);
  EXPECT_EQ(Fraction().Value(), 0.0F);
  EXPECT_EQ(Fraction(1.0F).Value(), 1.0F);
}

TEST(FractionTest, Compares) {
  EXPECT_LT(Fraction(0.25F), Fraction(0.5F));
  EXPECT_EQ(Fraction(0.5F), Fraction(0.5F));
}

#ifndef NDEBUG

// A share is within [0, 1]: a debug build aborts on one outside it.
TEST(FractionDeathTest, AbortsOutsideTheUnitInterval) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(Fraction(1.5F)),
               "fatal: invariant broken: .*within \\[0, 1\\]");
  EXPECT_DEATH(static_cast<void>(Fraction(-0.1F)), "invariant broken");
  EXPECT_DEATH(
      static_cast<void>(Fraction(std::numeric_limits<float>::quiet_NaN())),
      "invariant broken");
}

#endif

}  // namespace
}  // namespace umbra::core
