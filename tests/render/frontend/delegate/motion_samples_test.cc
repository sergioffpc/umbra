// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how many motion samples a value gets over the shutter, and what
// they hold (include/umbra/render/frontend/delegate/motion_samples.h). Three
// properties together show the resampling is right:
//
// - The count is the shutter's two ends plus each authored time strictly
//   inside it, capped at kMaxMotionSamples.
// - An authored key at the center of a centered shutter survives exactly as
//   the middle sample. Resampling loses no authored detail it can keep.
// - A value that does not move gets no motion samples. Devices then build
//   no motion for it.

#include "umbra/render/frontend/delegate/motion_samples.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "umbra/base/math/scalar.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::delegate {
namespace {

// A shutter centered on the frame.
constexpr scene::Shutter kCentered{.open = -0.25, .close = 0.25};

// Each authored time inside the shutter adds one sample to the two ends.
// Here one time is inside, and the two outside add nothing: 3 samples.
TEST(CountMotionSamplesTest, KeepsTheTimeWithinTheShutterBetweenItsEnds) {
  // A value authored on whole frames. Hydra gives the frame and the two
  // frames that bracket the shutter.
  constexpr std::array<float, 3> kTimes{-1.0F, 0.0F, 1.0F};

  const MotionSampleCount count = CountMotionSamples(kTimes, kCentered);

  EXPECT_EQ(count.count, 3U);
  EXPECT_EQ(count.outcome, MotionOutcome::kSampled);
}

// Authored times on the shutter's ends count as the ends, not as inner
// times. Two such times give 2 samples, not 4.
TEST(CountMotionSamplesTest, GivesTheShuttersEndsWithNoTimeWithinIt) {
  // Hydra gives the shutter's ends as sample times for some values.
  constexpr std::array<float, 2> kTimes{-0.25F, 0.25F};

  EXPECT_EQ(CountMotionSamples(kTimes, kCentered).count, 2U);
}

// A shutter of one instant has no motion blur, so a value gets 1 sample.
// Here three authored times still give 1.
TEST(CountMotionSamplesTest, GivesOneWithoutMotionBlur) {
  constexpr std::array<float, 3> kTimes{-1.0F, 0.0F, 1.0F};

  EXPECT_EQ(CountMotionSamples(kTimes, scene::Shutter{}).count, 1U);
}

// Times over the shutter [0, 1]: `within` times equally spaced strictly
// inside it, bracketed by 0 and 1.
std::array<float, kMaxMotionSamples + 1> TimesWithin(std::size_t within) {
  std::array<float, kMaxMotionSamples + 1> times{};
  for (std::size_t index = 0; index < within + 2; ++index) {
    times.at(index) =
        static_cast<float>(index) / static_cast<float>(within + 1);
  }
  return times;
}

// The cap is inclusive. Exactly kMaxMotionSamples − 2 inner times reach the
// cap without resampling down.
TEST(CountMotionSamplesTest, KeepsTheMostTimesWithinTheShutterThatFit) {
  constexpr std::size_t kWithin = kMaxMotionSamples - 2;
  const auto times = TimesWithin(kWithin);

  const MotionSampleCount count =
      CountMotionSamples(std::span(times).first(kWithin + 2),
                         scene::Shutter{.open = 0.0, .close = 1.0});

  EXPECT_EQ(count.count, kMaxMotionSamples);
  EXPECT_EQ(count.outcome, MotionOutcome::kSampled);
}

// A count past the cap is resampled down, and the outcome reports it for
// the warning. Here one inner time too many keeps the count at
// kMaxMotionSamples.
TEST(CountMotionSamplesTest, ResamplesDownMoreTimesWithinTheShutter) {
  constexpr std::size_t kWithin = kMaxMotionSamples - 1;
  const auto times = TimesWithin(kWithin);

  const MotionSampleCount count =
      CountMotionSamples(times, scene::Shutter{.open = 0.0, .close = 1.0});

  EXPECT_EQ(count.count, kMaxMotionSamples);
  EXPECT_EQ(count.outcome, MotionOutcome::kResampledDown);
}

// The value `weight` of the way from `start` to `end`.
constexpr auto kLerp = [](double start, double end, double weight) {
  return base::math::Lerp(start, end, weight);
};

// A key at the center of a centered shutter survives as the middle sample.
// Over [−0.25, 0.25], the middle sample is the authored peak itself, 1. The
// ends fall a quarter of the way from the peak to its neighbors: 0.75.
TEST(MotionOfTest, HasTheValueAtTheFrameAmongItsSamples) {
  // A value authored on whole frames that peaks at the frame.
  const TimedSamples<double> samples{
      .times = {-1.0F, 0.0F, 1.0F},
      .values = {0.0, 1.0, 0.0},
  };

  const Motion<double> motion = MotionOf(samples, kCentered, kLerp);

  EXPECT_EQ(motion.samples, (std::vector<double>{0.75, 1.0, 0.75}));
}

// A still value has no motion samples. Here equal values at every authored
// time collapse to none.
TEST(MotionOfTest, HasNoSamplesForAStillValue) {
  const TimedSamples<double> samples{
      .times = {-1.0F, 0.0F, 1.0F},
      .values = {2.0, 2.0, 2.0},
  };

  EXPECT_TRUE(MotionOf(samples, kCentered, kLerp).samples.empty());
}

}  // namespace
}  // namespace umbra::render::frontend::delegate
