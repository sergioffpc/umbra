// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how many motion samples a value gets over the shutter and what
// they hold (src/delegate/motion_samples.h). They check three properties
// that together show the resampling right: the count is the shutter's two
// ends plus each authored time strictly inside it, capped at
// kMaxMotionSamples; an authored key at the center of a centered shutter
// survives exactly as the middle sample, so resampling loses no authored
// detail when it can keep it; and a value that does not move gets no motion
// samples, so devices build no motion for it.

#include "motion_samples.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "host_copy.h"
#include "umbra/math/scalar.h"

namespace umbra::delegate::internal {
namespace {

// A shutter centered on the frame.
constexpr host::Shutter kCentered{.open = -0.25, .close = 0.25};

// One authored time inside the shutter adds one sample to the two ends, and
// the times outside it add none.
TEST(CountMotionSamplesTest, KeepsTheTimeWithinTheShutterBetweenItsEnds) {
  // Values authored on whole frames: Hydra gives the frame and those that
  // bracket the shutter.
  constexpr std::array<float, 3> kTimes{-1.0F, 0.0F, 1.0F};

  const MotionSampleCount count = CountMotionSamples(kTimes, kCentered);

  EXPECT_EQ(count.count, 3U);
  EXPECT_EQ(count.outcome, MotionOutcome::kSampled);
}

// Authored times on the shutter's ends count as the ends, not as inner
// times: two samples, not four.
TEST(CountMotionSamplesTest, GivesTheShuttersEndsWithNoTimeWithinIt) {
  // Hydra gives the shutter's ends as sample times for some values.
  constexpr std::array<float, 2> kTimes{-0.25F, 0.25F};

  EXPECT_EQ(CountMotionSamples(kTimes, kCentered).count, 2U);
}

// A shutter of one instant has no motion blur, whatever Hydra authored:
// one sample.
TEST(CountMotionSamplesTest, GivesOneWithoutMotionBlur) {
  constexpr std::array<float, 3> kTimes{-1.0F, 0.0F, 1.0F};

  EXPECT_EQ(CountMotionSamples(kTimes, host::Shutter{}).count, 1U);
}

// The shutter from 0 to 1, and `within` times equally spaced strictly within
// it, bracketed by 0 and 1.
std::array<float, kMaxMotionSamples + 1> TimesWithin(std::size_t within) {
  std::array<float, kMaxMotionSamples + 1> times{};
  for (std::size_t index = 0; index < within + 2; ++index) {
    times.at(index) =
        static_cast<float>(index) / static_cast<float>(within + 1);
  }
  return times;
}

// At exactly kMaxMotionSamples − 2 inner times the count reaches the cap
// without resampling down: the boundary of the cap is inclusive.
TEST(CountMotionSamplesTest, KeepsTheMostTimesWithinTheShutterThatFit) {
  constexpr std::size_t kWithin = kMaxMotionSamples - 2;
  const auto times = TimesWithin(kWithin);

  const MotionSampleCount count =
      CountMotionSamples(std::span(times).first(kWithin + 2),
                         host::Shutter{.open = 0.0, .close = 1.0});

  EXPECT_EQ(count.count, kMaxMotionSamples);
  EXPECT_EQ(count.outcome, MotionOutcome::kSampled);
}

// One inner time past the cap: the count stays at kMaxMotionSamples and the
// outcome reports the resampling, so the warning fires.
TEST(CountMotionSamplesTest, ResamplesDownMoreTimesWithinTheShutter) {
  constexpr std::size_t kWithin = kMaxMotionSamples - 1;
  const auto times = TimesWithin(kWithin);

  const MotionSampleCount count =
      CountMotionSamples(times, host::Shutter{.open = 0.0, .close = 1.0});

  EXPECT_EQ(count.count, kMaxMotionSamples);
  EXPECT_EQ(count.outcome, MotionOutcome::kResampledDown);
}

// The value `weight` of the way from `start` to `end`.
constexpr auto kLerp = [](double start, double end, double weight) {
  return math::Lerp(start, end, weight);
};

// Over the shutter [−0.25, 0.25], the ends fall a quarter of the way from
// the frame's key to its neighbors, 0.75 by linear blend, and the middle
// sample is the authored peak itself, 1.
TEST(MotionOfTest, HasTheValueAtTheFrameAmongItsSamples) {
  // A value authored on whole frames that peaks at the frame.
  const TimedSamples<double> samples{
      .times = {-1.0F, 0.0F, 1.0F},
      .values = {0.0, 1.0, 0.0},
  };

  const Motion<double> motion = MotionOf(samples, kCentered, kLerp);

  EXPECT_EQ(motion.samples, (std::vector<double>{0.75, 1.0, 0.75}));
}

// Equal values at every authored time collapse: a still value has no
// motion samples.
TEST(MotionOfTest, HasNoSamplesForAStillValue) {
  const TimedSamples<double> samples{
      .times = {-1.0F, 0.0F, 1.0F},
      .values = {2.0, 2.0, 2.0},
  };

  EXPECT_TRUE(MotionOf(samples, kCentered, kLerp).samples.empty());
}

}  // namespace
}  // namespace umbra::delegate::internal
