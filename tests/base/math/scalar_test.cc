// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the functions of one number of include/umbra/base/math/scalar.h on
// values worked by hand:
//
// - the interpolation at its ends and in between;
// - the clamp below, within and above its range, and of a NaN;
// - the finiteness test of finite, infinite and NaN numbers;
// - the test of a number within [0, 1].

#include "umbra/base/math/scalar.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

namespace umbra::base::math {
namespace {

// Lerp gives the ends at 0 and 1, and the point between them in between.
// From 2 to 6, a quarter of the way is 3.
TEST(ScalarTest, InterpolatesBetweenTwoNumbers) {
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 0.0), 2.0);
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 0.25), 3.0);
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 1.0), 6.0);
}

// Clamp brings a number into its range, and lets a NaN through. In [0, 1],
// −0.5 clamps to 0, 0.5 stays, and 1.5 clamps to 1.
TEST(ScalarTest, ClampsToItsRange) {
  EXPECT_FLOAT_EQ(Clamp(-0.5F, 0.0F, 1.0F), 0.0F);
  EXPECT_FLOAT_EQ(Clamp(0.5F, 0.0F, 1.0F), 0.5F);
  EXPECT_FLOAT_EQ(Clamp(1.5F, 0.0F, 1.0F), 1.0F);
  EXPECT_TRUE(
      std::isnan(Clamp(std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0)));
}

// IsFinite holds for a finite number. It fails for an infinity and a NaN.
TEST(ScalarTest, TellsAFiniteNumber) {
  EXPECT_TRUE(IsFinite(1.0F));
  EXPECT_FALSE(IsFinite(std::numeric_limits<float>::infinity()));
  EXPECT_FALSE(IsFinite(std::numeric_limits<float>::quiet_NaN()));
}

// IsWithinUnit holds for a number in the closed interval [0, 1]. It holds
// at 0 and 1, and fails for −0.5, 1.5 and a NaN.
TEST(ScalarTest, TellsANumberWithinTheUnitInterval) {
  EXPECT_TRUE(IsWithinUnit(0.0F));
  EXPECT_TRUE(IsWithinUnit(1.0F));
  EXPECT_FALSE(IsWithinUnit(-0.5F));
  EXPECT_FALSE(IsWithinUnit(1.5F));
  EXPECT_FALSE(IsWithinUnit(std::numeric_limits<float>::quiet_NaN()));
}

}  // namespace
}  // namespace umbra::base::math
