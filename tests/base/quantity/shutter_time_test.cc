// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks include/umbra/base/quantity/shutter_time.h. A shutter fraction is a
// float within [0, 1], and a frame offset is a double in frames. No raw
// number converts to either implicitly, and neither converts to the other.
// A debug build aborts on a shutter fraction outside its range, a NaN
// included.

#include "umbra/base/quantity/shutter_time.h"

#include <gtest/gtest.h>

#include <limits>
#include <type_traits>

namespace umbra::base::quantity {
namespace {

// A raw number is neither a shutter fraction nor a frame offset. Each is
// laid out as its number, so a GPU reads it as the host wrote it.
static_assert(!std::is_convertible_v<float, ShutterFraction>);
static_assert(!std::is_convertible_v<ShutterFraction, float>);
static_assert(sizeof(ShutterFraction) == sizeof(float));
static_assert(!std::is_convertible_v<double, FrameOffset>);
static_assert(sizeof(FrameOffset) == sizeof(double));

// A time in frames is not a fraction of the shutter. Neither is made from
// the other, even explicitly.
static_assert(!std::is_constructible_v<ShutterFraction, FrameOffset>);
static_assert(!std::is_constructible_v<FrameOffset, ShutterFraction>);

// A shutter fraction holds the fraction it is made from: 0.25 reads back
// as 0.25. A default one is 0, the shutter's open, and 1 is its close.
TEST(ShutterFractionTest, HoldsItsFraction) {
  EXPECT_EQ(ShutterFraction(0.25F).Value(), 0.25F);
  EXPECT_EQ(ShutterFraction().Value(), 0.0F);
  EXPECT_EQ(ShutterFraction(1.0F).Value(), 1.0F);
}

// Shutter fractions order as time does: 0.25 comes before 0.5.
TEST(ShutterFractionTest, Compares) {
  EXPECT_LT(ShutterFraction(0.25F), ShutterFraction(0.5F));
  EXPECT_EQ(ShutterFraction(0.5F), ShutterFraction(0.5F));
}

// Frame offsets subtract into the span between them, and a span scales by
// a number. A shutter from -0.25 to 0.5 spans 0.75 frames, and its middle
// lies 0.125 frames after the frame.
TEST(FrameOffsetTest, SpansAndScales) {
  const FrameOffset open(-0.25);
  const FrameOffset close(0.5);
  EXPECT_EQ((close - open).Value(), 0.75);
  EXPECT_EQ((open + ((close - open) * 0.5)).Value(), 0.125);
  EXPECT_LT(open, close);
}

// Two frame offsets divide into a number without unit: 0.25 frames are a
// third of 0.75 frames.
TEST(FrameOffsetTest, DividesIntoARatio) {
  EXPECT_DOUBLE_EQ(FrameOffset(0.25) / FrameOffset(0.75), 1.0 / 3.0);
}

#ifndef NDEBUG

// A ray is cast while the shutter is open. A debug build aborts on a
// fraction outside [0, 1]: 1.5, -0.1 and a NaN each break the invariant.
TEST(ShutterFractionDeathTest, AbortsOutsideTheShutter) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(ShutterFraction(1.5F)),
               "fatal: invariant broken: .*within \\[0, 1\\]");
  EXPECT_DEATH(static_cast<void>(ShutterFraction(-0.1F)), "invariant broken");
  EXPECT_DEATH(static_cast<void>(
                   ShutterFraction(std::numeric_limits<float>::quiet_NaN())),
               "invariant broken");
}

#endif

}  // namespace
}  // namespace umbra::base::quantity
