// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/uniform_number.h. A uniform number is a
// float within [0, 1): 0 is one, and so is the largest float below 1, but 1
// is not. No raw number converts to it implicitly, and it is not a fraction.
// A debug build aborts on 1, on a number outside [0, 1), and on a NaN.

#include "umbra/base/quantity/uniform_number.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <type_traits>

#include "umbra/base/quantity/fraction.h"

namespace umbra::base::quantity {
namespace {

// A raw number is not a uniform number, and a uniform number is not a raw
// number. Nor is it a fraction, either way. It is laid out as its float, and
// copies as its bytes.
static_assert(!std::is_convertible_v<float, UniformNumber>);
static_assert(!std::is_convertible_v<UniformNumber, float>);
static_assert(!std::is_convertible_v<Fraction, UniformNumber>);
static_assert(!std::is_convertible_v<UniformNumber, Fraction>);
static_assert(sizeof(UniformNumber) == sizeof(float));
static_assert(std::is_trivially_copyable_v<UniformNumber>);

// A uniform number holds the number it is made from: 0.25 reads back as
// 0.25. A default one is 0, and 0 and the largest float below 1 are valid.
TEST(UniformNumberTest, HoldsItsNumber) {
  EXPECT_EQ(UniformNumber(0.25F).Value(), 0.25F);
  EXPECT_EQ(UniformNumber().Value(), 0.0F);
  EXPECT_EQ(UniformNumber(0.0F).Value(), 0.0F);
  const float largest = std::nextafter(1.0F, 0.0F);
  EXPECT_EQ(UniformNumber(largest).Value(), largest);
}

// The largest uniform number is the largest float below 1.
TEST(UniformNumberTest, HasTheLargestFloatBelowOneAsItsLargest) {
  EXPECT_EQ(kLargestUniformNumber.Value(), std::nextafter(1.0F, 0.0F));
}

// Uniform numbers order and compare as their floats do: 0.25 is less than
// 0.5.
TEST(UniformNumberTest, Compares) {
  EXPECT_LT(UniformNumber(0.25F), UniformNumber(0.5F));
  EXPECT_EQ(UniformNumber(0.5F), UniformNumber(0.5F));
}

#ifndef NDEBUG

// A uniform number is within [0, 1), and a debug build aborts on one outside
// it. 1, 1.5, -0.1 and a NaN each abort with a broken invariant.
TEST(UniformNumberDeathTest, AbortsOutsideTheHalfOpenUnitInterval) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(UniformNumber(1.0F)),
               "fatal: invariant broken: .*within \\[0, 1\\)");
  EXPECT_DEATH(static_cast<void>(UniformNumber(1.5F)), "invariant broken");
  EXPECT_DEATH(static_cast<void>(UniformNumber(-0.1F)), "invariant broken");
  EXPECT_DEATH(
      static_cast<void>(UniformNumber(std::numeric_limits<float>::quiet_NaN())),
      "invariant broken");
}

#endif

}  // namespace
}  // namespace umbra::base::quantity
