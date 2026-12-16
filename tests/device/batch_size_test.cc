// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how many passes a device's next batch takes (see
// include/umbra/device/batch_size.h). The rule is right when the first batch is
// one pass, which measures the device, when every later one lasts about the
// target at the device's smoothed time per pass, but takes at most its share of
// the passes left while other devices take from them, and when neither a pass
// longer than the target nor one too short to measure takes the size out of its
// bounds: no pass, or more than a film counts. The tests tell the rule how
// long each batch took, so they read no clock and give the same sizes on any
// machine.

#include "umbra/device/batch_size.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <latch>
#include <string>
#include <thread>

#include "umbra/device/batch_log.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_counter.h"

namespace umbra::device {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::seconds;

// A device alone with more passes than any batch of these tests takes.
constexpr SharedPasses kAlone{.left = kMostSamplesCounted, .devices = 1};

// The size after the batches of a device that takes `pass` for each.
std::uint32_t SizeAt(std::chrono::duration<double> pass) {
  BatchSize size;
  size.Rendered(1, pass);
  return size.Next(kAlone);
}

TEST(BatchSizeTest, TheFirstBatchIsOnePass) {
  EXPECT_EQ(BatchSize().Next(kAlone), 1U);
}

// 100 ms hold 40 passes of 2.5 ms, and 3 whole ones of 30 ms.
TEST(BatchSizeTest, ABatchLastsTheTargetAtTheMeasuredTimePerPass) {
  EXPECT_EQ(SizeAt(microseconds(2500)), 40U);
  EXPECT_EQ(SizeAt(milliseconds(30)), 3U);
}

// The time is the pass's, not the batch's: 8 passes in 20 ms are 2.5 ms each.
TEST(BatchSizeTest, ABatchOfSeveralPassesMeasuresOne) {
  BatchSize size;
  size.Rendered(8, milliseconds(20));
  EXPECT_EQ(size.Next(kAlone), 40U);
}

TEST(BatchSizeTest, APassLongerThanTheTargetIsABatch) {
  EXPECT_EQ(SizeAt(seconds(3)), 1U);
}

// A batch too short for the clock took no time, and a later one may find
// the same: the size stays what a film counts.
TEST(BatchSizeTest, APassTooShortToMeasureAsksForTheMostAFilmCounts) {
  EXPECT_EQ(SizeAt(seconds(0)), kMostSamplesCounted);
  EXPECT_EQ(SizeAt(std::chrono::duration<double>(1e-12)), kMostSamplesCounted);
}

// From 10 ms a pass, a batch at 30 ms a pass, as one slowed by another
// process, takes the average to 20 ms, then one at 10 ms to 15 ms.
TEST(BatchSizeTest, TheTimePerPassIsSmoothedOverTheBatches) {
  BatchSize size;
  size.Rendered(1, milliseconds(10));
  EXPECT_EQ(size.Next(kAlone), 10U);
  size.Rendered(10, milliseconds(300));
  EXPECT_EQ(size.Next(kAlone), 5U);
  size.Rendered(5, milliseconds(50));
  EXPECT_EQ(size.Next(kAlone), 6U);
}

// A first pass slowed by what the device does once, as compiling its
// programs, sizes batches at most twofold larger each time.
TEST(BatchSizeTest, GrowsAtMostTwofoldAtATime) {
  BatchSize size;
  size.Rendered(1, milliseconds(100));
  std::uint32_t before = size.Next(kAlone);
  for (int batch = 0; batch < 5; ++batch) {
    size.Rendered(before, seconds(0));
    EXPECT_EQ(size.Next(kAlone), 2 * before);
    before = size.Next(kAlone);
  }
}

// 40 passes last the target. Of 1000 passes left, the share of one of 4
// devices, an eighth, is more; of 100, it is 13, and of the last ones, 1,
// never none.
TEST(BatchSizeTest, TakesAtMostItsShareOfThePassesLeftWhileOthersTake) {
  BatchSize size;
  size.Rendered(1, microseconds(2500));
  EXPECT_EQ(size.Next({.left = 1000, .devices = 4}), 40U);
  EXPECT_EQ(size.Next({.left = 100, .devices = 4}), 13U);
  EXPECT_EQ(size.Next({.left = 8, .devices = 4}), 1U);
  EXPECT_EQ(size.Next({.left = 1, .devices = 4}), 1U);
}

// No other device waits for a device alone, however few the passes left,
// and before a feed holds any there is nothing to share.
TEST(BatchSizeTest, SharesNothingAloneNorBeforeAnyPassIsAtHand) {
  BatchSize size;
  size.Rendered(1, microseconds(2500));
  EXPECT_EQ(size.Next({.left = 8, .devices = 1}), 40U);
  EXPECT_EQ(size.Next({.left = 0, .devices = 4}), 40U);
}

TEST(BatchSizeTest, AFixedSizeFollowsNoTime) {
  BatchSize size = BatchSize::Fixed(4);
  EXPECT_EQ(size.Next(kAlone), 4U);
  size.Rendered(4, seconds(1));
  EXPECT_EQ(size.Next(kAlone), 4U);
}

// The loop a device renders with asks the rule for its first batch, and
// whatever the machine's speed cuts after, every pass is in one batch.
TEST(BatchSizeTest, SizesTheLoopADeviceRendersWith) {
  constexpr std::uint32_t kPasses = 64;
  PassCounter passes(kPasses);
  BatchLog log(kPasses);
  const std::expected<void, std::string> rendered = passes.ForEachBatch(
      BatchSize(), log,
      [](PassBatch /*batch*/) { return std::expected<void, std::string>(); });
  ASSERT_TRUE(rendered.has_value());
  ASSERT_FALSE(log.records().empty());
  EXPECT_EQ(log.records().front().passes, 1U);
  EXPECT_EQ(log.passes(), kPasses);
  EXPECT_EQ(log.batches(), log.records().size());
}

// While another device holds its first batch, the loop of one whose passes take
// no time takes at most a quarter of the 63 passes left, not all of them, as
// it would alone, whatever the machine's speed.
TEST(BatchSizeTest, TheLoopLeavesPassesForTheOtherDevices) {
  PassCounter passes(64);
  std::latch held(1);
  std::latch release(1);
  const std::jthread other([&] {
    BatchLog log;
    const std::expected<void, std::string> rendered =
        passes.ForEachBatch(BatchSize(), log, [&](PassBatch /*batch*/) {
          held.count_down();
          release.wait();
          return std::expected<void, std::string>();
        });
    EXPECT_TRUE(rendered.has_value());
  });
  held.wait();
  std::uint32_t largest = 0;
  BatchLog log;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(BatchSize(), log, [&](PassBatch batch) {
        largest = std::max(largest, batch.size());
        return std::expected<void, std::string>();
      });
  release.count_down();

  EXPECT_TRUE(rendered.has_value());
  EXPECT_EQ(log.passes(), 63U);
  EXPECT_LE(largest, 16U);
}

}  // namespace
}  // namespace umbra::device
