// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the frames of a render: the time codes that a range and a step
// give (include/umbra/coordinator/directory/frames.h). The module is right
// when:
// - --frames reads as a range with both ends, or as one frame, and --step as
//   an interval above 0. Anything else is refused, with a message that names
//   the text;
// - a range gives one frame at its start, and one every step, up to its end.
//   The end gets a frame only when a step falls on it;
// - a time code is exact to 9 decimals, however many steps lead to it;
// - the range of --frames comes before the stage's own, and with neither the
//   one frame is at the default time;
// - a range with more frames than a run numbers is refused.

#include "umbra/coordinator/directory/frames.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::FrameCount;
using ::umbra::base::quantity::FrameIndex;
using ::umbra::base::quantity::TimeCode;
using ::umbra::base::quantity::TimeCodeInterval;

// The range from `start` to `end`.
FrameRange RangeOf(double start, double end) {
  return {.start = TimeCode(start), .end = TimeCode(end)};
}

// "1..10" is the range from 1 to 10, and both ends may be negative or have a
// fraction.
TEST(FramesTest, ParsesARangeWithBothEnds) {
  const auto whole = ParseFrames("1..10");
  const auto fractions = ParseFrames("-3..2.5");

  ASSERT_TRUE(whole.has_value()) << whole.error().message();
  EXPECT_EQ(whole->start, TimeCode(1.0));
  EXPECT_EQ(whole->end, TimeCode(10.0));
  ASSERT_TRUE(fractions.has_value()) << fractions.error().message();
  EXPECT_EQ(fractions->start, TimeCode(-3.0));
  EXPECT_EQ(fractions->end, TimeCode(2.5));
}

// A time code alone is a range that starts and ends on it.
TEST(FramesTest, ParsesOneFrameAsARangeOfItself) {
  const auto range = ParseFrames("12.5");

  ASSERT_TRUE(range.has_value()) << range.error().message();
  EXPECT_EQ(range->start, TimeCode(12.5));
  EXPECT_EQ(range->end, TimeCode(12.5));
}

// A time code is a decimal number with a digit first, and nothing after it.
// The error says which end is malformed, and quotes it.
TEST(FramesTest, RefusesAMalformedTimeCode) {
  for (const std::string_view text :
       {"", "..", ".5..2", "1e3", "12 ", "1..", "1...3", "a..b", "inf"}) {
    const auto range = ParseFrames(text);

    ASSERT_FALSE(range.has_value()) << text;
    EXPECT_EQ(range.error().code(), ErrorCode::kInvalidArgument) << text;
  }
  const auto first = ParseFrames("x..3");
  const auto last = ParseFrames("1..y");

  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().message(),
            "invalid first frame 'x': a time code such as 12 or 12.5 is "
            "expected");
  ASSERT_FALSE(last.has_value());
  EXPECT_EQ(last.error().message(),
            "invalid last frame 'y': a time code such as 12 or 12.5 is "
            "expected");
}

// A range never runs backward.
TEST(FramesTest, RefusesARangeWhoseStartFollowsItsEnd) {
  const auto range = ParseFrames("10..1");

  ASSERT_FALSE(range.has_value());
  EXPECT_EQ(range.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(range.error().message(),
            "invalid frames '10..1': the first frame follows the last");
}

// A step is an interval of time codes above 0.
TEST(FramesTest, ParsesAStepAboveZero) {
  const auto step = ParseStep("0.25");
  const auto zero = ParseStep("0");
  const auto negative = ParseStep("-2");
  const auto malformed = ParseStep("two");

  ASSERT_TRUE(step.has_value()) << step.error().message();
  EXPECT_EQ(*step, TimeCodeInterval(0.25));
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().message(), "invalid step '0': it must be above 0");
  ASSERT_FALSE(negative.has_value());
  EXPECT_EQ(negative.error().code(), ErrorCode::kInvalidArgument);
  ASSERT_FALSE(malformed.has_value());
  EXPECT_EQ(malformed.error().message(),
            "invalid step 'two': a time code such as 12 or 12.5 is expected");
}

// From 1 to 10 with a step of 4, the frames are at 1, 5 and 9. The end, 10,
// is no frame, since no step falls on it.
TEST(FramesTest, ARangeGivesAFrameAtEachStep) {
  const auto frames = Frames::Of(RangeOf(1.0, 10.0), TimeCodeInterval(4.0));

  ASSERT_TRUE(frames.has_value()) << frames.error().message();
  EXPECT_EQ(frames->count(), FrameCount(3));
  EXPECT_EQ(frames->At(FrameIndex(0)), TimeCode(1.0));
  EXPECT_EQ(frames->At(FrameIndex(1)), TimeCode(5.0));
  EXPECT_EQ(frames->At(FrameIndex(2)), TimeCode(9.0));
  ASSERT_TRUE(frames->range().has_value());
  EXPECT_EQ(frames->range()->end, TimeCode(10.0));
  EXPECT_EQ(frames->step(), TimeCodeInterval(4.0));
}

// The end is a frame when a step falls on it: 1 to 24 by 1 has 24 frames, and
// a range of one time code has one.
TEST(FramesTest, TheEndIsAFrameWhenAStepFallsOnIt) {
  const auto all = Frames::Of(RangeOf(1.0, 24.0), TimeCodeInterval(1.0));
  const auto one = Frames::Of(RangeOf(7.0, 7.0), TimeCodeInterval(1.0));

  ASSERT_TRUE(all.has_value());
  EXPECT_EQ(all->count(), FrameCount(24));
  EXPECT_EQ(all->At(FrameIndex(23)), TimeCode(24.0));
  ASSERT_TRUE(one.has_value());
  EXPECT_EQ(one->count(), FrameCount(1));
  EXPECT_EQ(one->At(FrameIndex(0)), TimeCode(7.0));
}

// 0.1 has no exact double, so 3 × 0.1 is 0.30000000000000004, and 0.3 / 0.1
// is 2.9999999999999996. The frames are still 0, 0.1, 0.2 and 0.3: four of
// them, and the last is 0.3 as a file's name shows it.
TEST(FramesTest, ATimeCodeIsExactToNineDecimals) {
  const auto frames = Frames::Of(RangeOf(0.0, 0.3), TimeCodeInterval(0.1));

  ASSERT_TRUE(frames.has_value());
  EXPECT_EQ(frames->count(), FrameCount(4));
  EXPECT_EQ(frames->At(FrameIndex(3)), TimeCode(0.3));
}

// A million frames in, the time code still has no error left from the steps
// before it: frame 1,000,000 of a step of 0.1 is at 100000.
TEST(FramesTest, AFarFrameCarriesNoErrorOfTheStepsBeforeIt) {
  const auto frames = Frames::Of(RangeOf(0.0, 200000.0), TimeCodeInterval(0.1));

  ASSERT_TRUE(frames.has_value());
  EXPECT_EQ(frames->At(FrameIndex(1000000)), TimeCode(100000.0));
}

// A run numbers its frames in 32 bits, so a range gives at most 2³² − 1
// frames. From 0 to 4294967294 there are that many, and one more is refused,
// with advice.
TEST(FramesTest, RefusesMoreFramesThanARunNumbers) {
  const TimeCodeInterval step(1.0);

  const auto most = Frames::Of(RangeOf(0.0, 4294967294.0), step);
  const auto one_more = Frames::Of(RangeOf(0.0, 4294967295.0), step);

  ASSERT_TRUE(most.has_value()) << most.error().message();
  EXPECT_EQ(most->count(), FrameCount(4294967295U));
  EXPECT_EQ(most->At(FrameIndex(4294967294U)), TimeCode(4294967294.0));
  ASSERT_FALSE(one_more.has_value());
  EXPECT_EQ(one_more.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(one_more.error().message(),
            "4.29e+09 frames, more than one process renders; give fewer "
            "--frames or a larger --step");
}

// Frames made from nothing are the default time alone: one frame, with no
// time code and no range.
TEST(FramesTest, TheDefaultTimeIsOneFrameWithoutATimeCode) {
  const Frames frames;

  EXPECT_EQ(frames.count(), FrameCount(1));
  EXPECT_EQ(frames.At(FrameIndex(0)), std::nullopt);
  EXPECT_FALSE(frames.range().has_value());
  EXPECT_EQ(frames.step(), TimeCodeInterval(1.0));
}

// --frames comes first, then the stage's own range, then the default time.
TEST(FramesTest, TheRequestedRangeComesBeforeTheStages) {
  const TimeCodeInterval step(1.0);

  const auto requested = FramesOf(RangeOf(5.0, 6.0), RangeOf(1.0, 24.0), step);
  const auto stage = FramesOf(std::nullopt, RangeOf(1.0, 24.0), step);
  const auto neither = FramesOf(std::nullopt, std::nullopt, step);

  ASSERT_TRUE(requested.has_value());
  EXPECT_EQ(requested->count(), FrameCount(2));
  EXPECT_EQ(requested->At(FrameIndex(0)), TimeCode(5.0));
  ASSERT_TRUE(stage.has_value());
  EXPECT_EQ(stage->count(), FrameCount(24));
  ASSERT_TRUE(neither.has_value());
  EXPECT_EQ(neither->count(), FrameCount(1));
  EXPECT_EQ(neither->At(FrameIndex(0)), std::nullopt);
}

// A stage may state an end before its start. Nothing has checked its range,
// so FramesOf refuses it, and says to give --frames.
TEST(FramesTest, RefusesAStageWhoseEndPrecedesItsStart) {
  const auto frames =
      FramesOf(std::nullopt, RangeOf(24.0, 1.0), TimeCodeInterval(1.0));

  ASSERT_FALSE(frames.has_value());
  EXPECT_EQ(frames.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(frames.error().message(),
            "the stage's endTimeCode, 1, precedes its startTimeCode, 24; give "
            "--frames");
}

}  // namespace
}  // namespace umbra::coordinator::directory
