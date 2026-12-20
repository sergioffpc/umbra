// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how many passes a device's next batch takes
// (include/umbra/contract/pass/batch_size.h). The rule is right when these
// hold:
//
// - The first batch is one pass, which measures the device.
// - Every later batch lasts about the target, at the device's smoothed time
//   per pass.
// - While other devices take passes too, a batch takes at most its share of
//   the passes left.
// - Neither a pass longer than the target nor one too short to measure takes
//   the size out of its bounds. The bounds are one pass and the most a film
//   counts.
// - A slower device takes no more passes than it finishes before the others
//   finish the rest, which may be none. The fastest device, and a device
//   alone, take on.
// - The time per sample lasts the run. Only the run's first batch is one
//   pass, and a product of another resolution starts from the kept time.
//
// The tests tell the rule how long each batch took. So they read no clock,
// and give the same sizes on any machine.

#include "umbra/contract/pass/batch_size.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <latch>
#include <string>
#include <thread>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/pass_counter.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::PassCount;
using base::quantity::SampleCount;
using std::chrono::microseconds;
using std::chrono::milliseconds;
using std::chrono::seconds;

// The most passes a batch holds: one for each sample a film counts.
constexpr PassCount kMostPasses =
    base::quantity::PassesOf(film::kMostSamplesCounted);

// A device alone with more passes than any batch of these tests takes.
constexpr SharedPasses kAlone{.left = kMostPasses,
                              .devices = base::quantity::DeviceCount(1),
                              .others = {}};

// The size of the next batch, after one pass that took `pass`.
PassCount SizeAt(std::chrono::duration<double> pass) {
  BatchSize size;
  size.Rendered(PassCount(1), pass);
  return size.Next(kAlone);
}

// The first batch measures the device: a size that has seen no batch asks
// for one pass.
TEST(BatchSizeTest, TheFirstBatchIsOnePass) {
  EXPECT_EQ(BatchSize().Next(kAlone), PassCount(1));
}

// A batch lasts the target at the measured time per pass. 100 ms hold 40
// passes of 2.5 ms, and 3 whole passes of 30 ms.
TEST(BatchSizeTest, ABatchLastsTheTargetAtTheMeasuredTimePerPass) {
  EXPECT_EQ(SizeAt(microseconds(2500)), PassCount(40));
  EXPECT_EQ(SizeAt(milliseconds(30)), PassCount(3));
}

// The rule measures the time of a pass, not of a batch. 8 passes in 20 ms
// take 2.5 ms each, so the next batch is 40 passes.
TEST(BatchSizeTest, ABatchOfSeveralPassesMeasuresOne) {
  BatchSize size;
  size.Rendered(PassCount(8), milliseconds(20));
  EXPECT_EQ(size.Next(kAlone), PassCount(40));
}

// A batch holds at least one pass. A pass of 3 s, longer than the target,
// is a batch of one.
TEST(BatchSizeTest, APassLongerThanTheTargetIsABatch) {
  EXPECT_EQ(SizeAt(seconds(3)), PassCount(1));
}

// A batch holds at most what a film counts. A batch too short for the clock
// took no time, and a later batch may measure the same. A pass of 0 s or of
// 1 ps asks for kMostSamplesCounted.
TEST(BatchSizeTest, APassTooShortToMeasureAsksForTheMostAFilmCounts) {
  EXPECT_EQ(SizeAt(seconds(0)), kMostPasses);
  EXPECT_EQ(SizeAt(std::chrono::duration<double>(1e-12)), kMostPasses);
}

// The time per pass is a moving average. From 10 ms a pass, a batch at
// 30 ms a pass, slowed by another process, takes the average to 20 ms. A
// batch at 10 ms then takes it to 15 ms.
TEST(BatchSizeTest, TheTimePerPassIsSmoothedOverTheBatches) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  EXPECT_EQ(size.Next(kAlone), PassCount(10));
  size.Rendered(PassCount(10), milliseconds(300));
  EXPECT_EQ(size.Next(kAlone), PassCount(5));
  size.Rendered(PassCount(5), milliseconds(50));
  EXPECT_EQ(size.Next(kAlone), PassCount(6));
}

// Batches grow at most twofold at a time. A first pass is slowed by what
// the device does once, such as compiling its programs. Then even passes of
// no time make each batch only twice the last.
TEST(BatchSizeTest, GrowsAtMostTwofoldAtATime) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(100));
  PassCount before = size.Next(kAlone);
  for (int batch = 0; batch < 5; ++batch) {
    size.Rendered(before, seconds(0));
    EXPECT_EQ(size.Next(kAlone), before + before);
    before = size.Next(kAlone);
  }
}

// While other devices take passes, a batch takes at most its share. 40
// passes last the target. One of 4 devices may take an eighth of the passes
// left:
//
// - Of 1000 left, the share is more than 40, so the batch is 40.
// - Of 100 left, the share is 13.
// - Of the last few, the share is 1, never none.
TEST(BatchSizeTest, TakesAtMostItsShareOfThePassesLeftWhileOthersTake) {
  BatchSize size;
  size.Rendered(PassCount(1), microseconds(2500));
  EXPECT_EQ(size.Next({.left = PassCount(1000),
                       .devices = base::quantity::DeviceCount(4),
                       .others = {}}),
            PassCount(40));
  EXPECT_EQ(size.Next({.left = PassCount(100),
                       .devices = base::quantity::DeviceCount(4),
                       .others = {}}),
            PassCount(13));
  EXPECT_EQ(size.Next({.left = PassCount(8),
                       .devices = base::quantity::DeviceCount(4),
                       .others = {}}),
            PassCount(1));
  EXPECT_EQ(size.Next({.left = PassCount(1),
                       .devices = base::quantity::DeviceCount(4),
                       .others = {}}),
            PassCount(1));
}

// The share applies only when it is needed. No other device waits for a
// device alone, however few the passes left. Before a feed holds any pass,
// there is nothing to share.
TEST(BatchSizeTest, SharesNothingAloneNorBeforeAnyPassIsAtHand) {
  BatchSize size;
  size.Rendered(PassCount(1), microseconds(2500));
  EXPECT_EQ(size.Next({.left = PassCount(8),
                       .devices = base::quantity::DeviceCount(1),
                       .others = {}}),
            PassCount(40));
  EXPECT_EQ(size.Next({.left = PassCount(0),
                       .devices = base::quantity::DeviceCount(4),
                       .others = {}}),
            PassCount(40));
}

// The other devices of a GPU that renders a pass in 1 ms.
constexpr OtherDevices kOneGpu{
    .pass_time_together = milliseconds(1),
    .fastest_pass_time = milliseconds(1),
    .company = Company::kHere,
};

// The passes `left` shared with one GPU of 1 ms a pass.
SharedPasses WithOneGpu(PassCount left) {
  return {.left = left,
          .devices = base::quantity::DeviceCount(2),
          .others = kOneGpu};
}

// A device of 10 ms a pass, beside a GPU of 1 ms, finishes b passes in time
// when 10·b ≤ L − b, so b ≤ L/11. Of 10 passes left it takes none: the GPU
// renders them before the device renders one. Of 22 it takes 2, which last
// 20 ms, as the 20 others do on the GPU. Of 1000, the target of 10 passes
// binds first.
TEST(BatchSizeTest, ASlowerDeviceTakesOnlyWhatItFinishesInTime) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  EXPECT_EQ(size.Next(WithOneGpu(PassCount(10))), PassCount(0));
  EXPECT_EQ(size.Next(WithOneGpu(PassCount(11))), PassCount(1));
  EXPECT_EQ(size.Next(WithOneGpu(PassCount(22))), PassCount(2));
  EXPECT_EQ(size.Next(WithOneGpu(PassCount(1000))), PassCount(10));
}

// R sums the rates of every other device. Two GPUs of 2 ms a pass render a
// pass in 1 ms between them. So a device of 10 ms takes what it would beside
// one GPU of 1 ms.
TEST(BatchSizeTest, TheOthersRatesAddUp) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  const SharedPasses shared{
      .left = PassCount(22),
      .devices = base::quantity::DeviceCount(3),
      .others = {.pass_time_together = milliseconds(1),
                 .fastest_pass_time = milliseconds(2),
                 .company = Company::kHere},
  };
  EXPECT_EQ(size.Next(shared), PassCount(2));
}

// No device takes the last passes sooner than the fastest. So the fastest
// device is not limited, down to the last pass. Nor is a device as fast as
// the fastest other.
TEST(BatchSizeTest, TheFastestDeviceTakesTheTail) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(1));
  const SharedPasses beside_a_cpu{
      .left = PassCount(1),
      .devices = base::quantity::DeviceCount(2),
      .others = {.pass_time_together = milliseconds(10),
                 .fastest_pass_time = milliseconds(10),
                 .company = Company::kHere},
  };
  EXPECT_EQ(size.Next(beside_a_cpu), PassCount(1));
  EXPECT_EQ(size.Next(WithOneGpu(PassCount(1))), PassCount(1));
}

// A device alone, or beside devices that show no time yet, is not limited
// by the others' times. No device of a known speed would take its passes.
// Of the last pass, a device of 10 ms alone asks for its 10 passes of the
// target, and the counter cuts the batch. Beside a device with no time, it
// asks for its share of 8 passes, 2.
TEST(BatchSizeTest, ADeviceAloneIsNeverLimited) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  EXPECT_EQ(size.Next({.left = PassCount(1),
                       .devices = base::quantity::DeviceCount(1),
                       .others = {}}),
            PassCount(10));
  EXPECT_EQ(size.Next({.left = PassCount(8),
                       .devices = base::quantity::DeviceCount(2),
                       .others = {}}),
            PassCount(2));
}

// A device that starts a product before the devices it expects has no one
// to compare with. Its first batch of the product is one pass, as a blind
// one. Its next batch, and the first of a product it starts with company,
// last the target: 10 passes of 10 ms.
TEST(BatchSizeTest, ADeviceAheadOfTheOthersTakesOnePassFirst) {
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  size.ForProduct(base::quantity::PixelCount(1));
  const SharedPasses ahead{
      .left = PassCount(16),
      .devices = base::quantity::DeviceCount(1),
      .others = {.pass_time_together = {},
                 .fastest_pass_time = {},
                 .company = Company::kToCome},
  };
  EXPECT_EQ(size.Next(ahead), PassCount(1));
  size.Rendered(PassCount(1), milliseconds(10));
  EXPECT_EQ(size.Next(ahead), PassCount(10));

  size.ForProduct(base::quantity::PixelCount(1));
  EXPECT_EQ(size.Next(kAlone), PassCount(10));
}

// The time lasts the run, as a time per sample. The first product, of 1000
// pixels, starts with one pass, which takes 10 ms: 10 µs a sample. A product
// of 4000 pixels then takes 40 ms a pass, and its first batch is 2 passes.
// One of 250 pixels takes 2.5 ms a pass, and its first batch is 40 passes.
TEST(BatchSizeTest, LaterProductsStartFromTheKeptTimePerSample) {
  BatchSize size;
  size.ForProduct(base::quantity::PixelCount(1000));
  EXPECT_FALSE(size.PassTime().has_value());
  EXPECT_EQ(size.Next(kAlone), PassCount(1));
  size.Rendered(PassCount(1), milliseconds(10));

  size.ForProduct(base::quantity::PixelCount(4000));
  ASSERT_TRUE(size.PassTime().has_value());
  EXPECT_DOUBLE_EQ(size.PassTime()->count(), 0.04);
  EXPECT_EQ(size.Next(kAlone), PassCount(2));

  size.ForProduct(base::quantity::PixelCount(250));
  EXPECT_EQ(size.Next(kAlone), PassCount(40));
}

// A fixed size ignores the time. A batch of 4 passes that takes 1 s leaves
// the next batch at 4 passes.
TEST(BatchSizeTest, AFixedSizeFollowsNoTime) {
  BatchSize size = BatchSize::Fixed(PassCount(4));
  EXPECT_EQ(size.Next(kAlone), PassCount(4));
  size.Rendered(PassCount(4), seconds(1));
  EXPECT_EQ(size.Next(kAlone), PassCount(4));
}

// The loop a device renders with takes its sizes from the rule. Its first
// batch is one pass. Whatever sizes the machine's speed gives after, every
// pass is in exactly one batch.
TEST(BatchSizeTest, SizesTheLoopADeviceRendersWith) {
  constexpr std::uint32_t kPasses = 64;
  PassCounter passes{SampleCount(kPasses)};
  BatchLog log{base::quantity::BatchCount(kPasses)};
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(BatchSize(), log, [](film::PassBatch /*batch*/) {
        return std::expected<void, std::string>();
      });
  ASSERT_TRUE(rendered.has_value());
  ASSERT_FALSE(log.records().empty());
  EXPECT_EQ(log.records().front().passes, PassCount(1));
  EXPECT_EQ(log.passes(), PassCount(kPasses));
  EXPECT_EQ(log.batches().Value(), log.records().size());
}

// The loop leaves passes for the other devices. Another device holds its
// first batch. A device whose passes take no time then takes at most a
// quarter of the 63 passes left. Alone, it would take all of them. This
// holds whatever the machine's speed.
TEST(BatchSizeTest, TheLoopLeavesPassesForTheOtherDevices) {
  PassCounter passes{SampleCount(64)};
  std::latch held(1);
  std::latch release(1);
  const std::jthread other([&] {
    BatchLog log;
    const std::expected<void, std::string> rendered =
        passes.ForEachBatch(BatchSize(), log, [&](film::PassBatch /*batch*/) {
          held.count_down();
          release.wait();
          return std::expected<void, std::string>();
        });
    EXPECT_TRUE(rendered.has_value());
  });
  held.wait();
  PassCount largest;
  BatchLog log;
  const std::expected<void, std::string> rendered =
      passes.ForEachBatch(BatchSize(), log, [&](film::PassBatch batch) {
        largest = std::max(largest, batch.size());
        return std::expected<void, std::string>();
      });
  release.count_down();

  EXPECT_TRUE(rendered.has_value());
  EXPECT_EQ(log.passes(), PassCount(63));
  EXPECT_LE(largest, PassCount(16));
}

}  // namespace
}  // namespace umbra::contract::pass
