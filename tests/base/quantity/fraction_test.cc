// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/fraction.h. A fraction is a float within
// [0, 1]. No raw number converts to it implicitly. A debug build aborts on
// a share outside that range, a NaN included.

#include "umbra/base/quantity/fraction.h"

#include <gtest/gtest.h>

#include <limits>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// A raw number is not a fraction, and a fraction is not a raw number. A
// fraction is laid out as its float.
static_assert(!std::is_convertible_v<float, Fraction>);
static_assert(!std::is_convertible_v<Fraction, float>);
static_assert(sizeof(Fraction) == sizeof(float));

// A fraction holds the share it is made from: 0.25 reads back as 0.25. A
// default fraction is 0, and the bounds 0 and 1 are valid.
TEST(FractionTest, HoldsItsShare) {
  EXPECT_EQ(Fraction(0.25F).Value(), 0.25F);
  EXPECT_EQ(Fraction().Value(), 0.0F);
  EXPECT_EQ(Fraction(1.0F).Value(), 1.0F);
}

// Fractions order and compare as their shares do: 0.25 is less than 0.5.
TEST(FractionTest, Compares) {
  EXPECT_LT(Fraction(0.25F), Fraction(0.5F));
  EXPECT_EQ(Fraction(0.5F), Fraction(0.5F));
}

#ifndef NDEBUG

// A share is within [0, 1], and a debug build aborts on one outside it.
// 1.5, -0.1 and a NaN each abort with a broken invariant.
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
}  // namespace umbra::base::quantity
