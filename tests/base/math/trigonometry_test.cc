// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the sine, the cosine and the arc cosine of
// include/umbra/base/math/trigonometry.h.
//
// At compile time, they take an angle in radians. They take neither an
// angle in degrees nor a bare number. At run time, the test checks the
// sine, the cosine and the arc cosine of angles worked by hand.

#include "umbra/base/math/trigonometry.h"

#include <gtest/gtest.h>

#include <numbers>

#include "umbra/base/quantity/quantity.h"

namespace umbra::base::math {
namespace {

// Whether Sin(angle) and Cos(angle) compile for an angle of type `T`.
template <typename T>
concept HasSineAndCosine = requires(T angle) {
  Sin(angle);
  Cos(angle);
};

static_assert(HasSineAndCosine<quantity::Radians<float>>);
static_assert(HasSineAndCosine<quantity::Radians<double>>);
static_assert(!HasSineAndCosine<quantity::Degrees<float>>);
static_assert(!HasSineAndCosine<float>);

// Sin and Cos give the sine and cosine of an angle. At 30°, the sine is
// 1/2 and the cosine is √3/2.
TEST(TrigonometryTest, GivesTheSineAndCosineOfAnAngle) {
  const quantity::Radians<double> angle =
      quantity::ToRadians(quantity::Degrees<double>(30.0));
  EXPECT_DOUBLE_EQ(Sin(angle), 0.5);
  EXPECT_DOUBLE_EQ(Cos(angle), 0.5 * std::numbers::sqrt3);
}

// Acos gives the angle of a cosine, in radians. The cosine −1 gives π,
// and the cosine 1/2 gives 60°.
TEST(TrigonometryTest, GivesTheAngleOfACosine) {
  EXPECT_DOUBLE_EQ(Acos(-1.0).Value(), std::numbers::pi);
  EXPECT_DOUBLE_EQ(quantity::ToDegrees(Acos(0.5)).Value(), 60.0);
}

}  // namespace
}  // namespace umbra::base::math
