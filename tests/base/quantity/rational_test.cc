// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/rational.h. A rational keeps the two
// integers it is made from, and compares by the number they make. No raw
// number converts to it implicitly. A denominator of 0 or below aborts.

#include "umbra/base/quantity/rational.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// A raw number is not a rational, and a rational is not a raw number. Both
// terms are signed, and a rational is laid out as its two terms.
static_assert(!std::is_convertible_v<std::int32_t, Rational>);
static_assert(!std::is_convertible_v<double, Rational>);
static_assert(!std::is_convertible_v<Rational, double>);
static_assert(std::is_signed_v<decltype(Rational().Numerator())>);
static_assert(std::is_signed_v<decltype(Rational().Denominator())>);
static_assert(sizeof(Rational) == 2 * sizeof(std::int32_t));

// A rational is a constant expression: 24000/1001 is known as it compiles.
static_assert(Rational(24000, 1001).Numerator() == 24000);
static_assert(Rational(24000, 1001) == Rational(48000, 2002));

// A rational keeps its terms as given, not reduced: 48/2 reads back as 48
// and 2. A default rational is 0/1.
TEST(RationalTest, KeepsItsTerms) {
  const Rational rate(48, 2);
  EXPECT_EQ(rate.Numerator(), 48);
  EXPECT_EQ(rate.Denominator(), 2);
  EXPECT_EQ(Rational().Numerator(), 0);
  EXPECT_EQ(Rational().Denominator(), 1);
}

// Two rationals are equal when they are the same number: 24/1 is 48/2, and
// 24000/1001 is neither 24/1 nor 2997/125, the fraction of 23.976.
TEST(RationalTest, ComparesByItsNumber) {
  EXPECT_EQ(Rational(24, 1), Rational(48, 2));
  EXPECT_NE(Rational(24000, 1001), Rational(24, 1));
  EXPECT_NE(Rational(24000, 1001), Rational(2997, 125));
  EXPECT_NE(Rational(-1, 2), Rational(1, 2));
}

// The comparison is exact at the largest terms, whose products pass 32
// bits: (2³¹ − 1)/1 is not (2³¹ − 2)/1, and equals itself.
TEST(RationalTest, ComparesTheLargestTermsExactly) {
  constexpr std::int32_t kMax = std::numeric_limits<std::int32_t>::max();
  EXPECT_NE(Rational(kMax, kMax - 1), Rational(kMax - 1, kMax));
  EXPECT_EQ(Rational(kMax, kMax), Rational(1, 1));
}

// The numerator carries the sign. A denominator of 0 is no number, and a
// negative one would give the sign two places: both abort, in every build.
TEST(RationalDeathTest, AbortsOnADenominatorNotAboveZero) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(Rational(24, 0)),
               "fatal: invariant broken: .*denominator");
  EXPECT_DEATH(static_cast<void>(Rational(24, -1)), "invariant broken");
}

}  // namespace
}  // namespace umbra::base::quantity
