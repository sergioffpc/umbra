// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the functions of one number of include/umbra/math/scalar.h on
// values worked by hand: the interpolation's ends and middle, the clamp
// below, within and above its range and of a NaN, and the finiteness test
// of finite, infinite and NaN numbers.

#include "umbra/math/scalar.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

namespace umbra::math {
namespace {

TEST(ScalarTest, InterpolatesBetweenTwoNumbers) {
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 0.0), 2.0);
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 0.25), 3.0);
  EXPECT_DOUBLE_EQ(Lerp(2.0, 6.0, 1.0), 6.0);
}

TEST(ScalarTest, ClampsToItsRange) {
  EXPECT_FLOAT_EQ(Clamp(-0.5F, 0.0F, 1.0F), 0.0F);
  EXPECT_FLOAT_EQ(Clamp(0.5F, 0.0F, 1.0F), 0.5F);
  EXPECT_FLOAT_EQ(Clamp(1.5F, 0.0F, 1.0F), 1.0F);
  EXPECT_TRUE(
      std::isnan(Clamp(std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0)));
}

TEST(ScalarTest, TellsAFiniteNumber) {
  EXPECT_TRUE(IsFinite(1.0F));
  EXPECT_FALSE(IsFinite(std::numeric_limits<float>::infinity()));
  EXPECT_FALSE(IsFinite(std::numeric_limits<float>::quiet_NaN()));
}

}  // namespace
}  // namespace umbra::math
