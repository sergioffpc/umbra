// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/fraction.h. A fraction is a float within
// [0, 1]. No raw number converts to it implicitly. A debug build aborts on
// a share outside that range, a NaN included. A part of a whole and a count
// of hundredths each make a fraction that is within the range.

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

// A share of a whole is the part over the whole: 1 of 4 is 0.25. A part
// above its whole is the whole share, and a whole of nothing has no part.
TEST(FractionTest, IsAPartOfAWhole) {
  EXPECT_EQ(ShareOf(1, 4), Fraction(0.25F));
  EXPECT_EQ(ShareOf(3.0, 2.0), Fraction(1.0F));
  EXPECT_EQ(ShareOf(1.0, 0.0), Fraction());
  EXPECT_EQ(ShareOf(-1.0, 2.0), Fraction());
  EXPECT_EQ(ShareOf(std::numeric_limits<double>::quiet_NaN(), 2.0), Fraction());
}

// A whole percentage is a count of hundredths: 29 hundredths are the share
// 0.29, and 100 are the whole.
TEST(FractionTest, IsMadeFromHundredths) {
  EXPECT_EQ(FromHundredths(29), Fraction(0.29F));
  EXPECT_EQ(FromHundredths(0), Fraction());
  EXPECT_EQ(FromHundredths(100), Fraction(1.0F));
}

// A share rounds to the whole hundredths nearest to it, and a half rounds
// up. 7 of 40 is 17.5 hundredths, which the fraction's float holds as a
// little less. It still rounds to 18.
TEST(FractionTest, RoundsToWholeHundredths) {
  EXPECT_EQ(RoundToHundredths(Fraction(0.244F)), FromHundredths(24));
  EXPECT_EQ(RoundToHundredths(Fraction(0.246F)), FromHundredths(25));
  EXPECT_EQ(RoundToHundredths(ShareOf(7, 40)), FromHundredths(18));
  EXPECT_EQ(RoundToHundredths(ShareOf(1, 200)), FromHundredths(1));
  EXPECT_EQ(RoundToHundredths(Fraction(1.0F)), FromHundredths(100));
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
