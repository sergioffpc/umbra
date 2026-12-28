// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the loop that devices take their sample passes with
// (PassCounter::ForEachBatch, include/umbra/contract/pass/pass_counter.h).
// Every pass has to be rendered once, even when a device fails or steps aside.
// So these have to hold:
//
// - When a device fails to hand its film over before a wait, it renders no
//   batch after. A batch that it took meanwhile goes back to the feed, so no
//   pass stays with a failed device.
// - A slower device leaves the last passes to a faster one. With no feed, it
//   leaves the product. With one, it hands its film over, as when it finds no
//   pass, and waits.
// - A device that waits so takes the passes once the faster device leaves.
// - A device that starts a product before the others takes one pass first.
//
// The tests set the devices' times per pass before they render. The times of
// the batches themselves come from the clock, and change no decision.

#include "umbra/contract/pass/pass_counter.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <latch>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::PassCount;
using base::quantity::PassIndex;
using base::quantity::SampleCount;
using film::PassBatch;

// The passes [first, end), as a batch.
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The zone of the blocks: one image tile, so that a pass of a block is one
// pass of an image tile.
constexpr product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// `passes` as a block of kZone.
Block BlockOf(PassBatch passes) { return {.zone = kZone, .passes = passes}; }

// A feed that takes lost passes back, as a render node's does. Its one
// block comes while its device hands its film over before a wait.
class TakingBackFeed final : public PassFeed {
 public:
  film::PassBatch Take(PassCount /*size*/) override { return {}; }

  film::PassBatch TakeOrIdle(PassCount /*size*/, FeedIdle& idle) override {
    if (given_) {
      return {};
    }
    idle.BeforeWait();
    given_ = true;
    return Passes(0, 4);
  }

  [[nodiscard]] bool CanTakeBack() const override { return true; }

  void Lost(const film::LostPasses& lost) override { lost_.push_back(lost); }

  // The passes lost, in the order they came back.
  [[nodiscard]] const std::vector<film::LostPasses>& lost() const {
    return lost_;
  }

 private:
  bool given_ = false;
  std::vector<film::LostPasses> lost_;
};

// A device whose hand-over fails before a wait renders no batch it takes
// after. That batch goes back to the feed, none of it finished.
TEST(PassCounterTest, ABatchTakenAfterAFailedHandOverGoesBack) {
  TakingBackFeed feed;
  PassCounter passes(SampleCount(16), feed);
  passes.SetImage(kZone);
  BatchLog log;
  std::vector<PassBatch> rendered;

  const auto result = passes.ForEachBatch(
      BatchSize::Fixed(PassCount(2)), log,
      [&rendered](PassBatch batch) -> std::expected<void, base::core::Error> {
        rendered.push_back(batch);
        return {};
      },
      []() -> std::expected<void, base::core::Error> {
        return std::unexpected(base::core::Error(
            base::core::ErrorCode::kUnavailable, "the copy failed"));
      });

  ASSERT_FALSE(result.has_value());
  EXPECT_TRUE(rendered.empty());
  ASSERT_EQ(feed.lost().size(), 1U);
  EXPECT_EQ(feed.lost().front().ranges,
            film::ZonePasses(kZone, film::PassRanges{Passes(0, 4)}));
  EXPECT_EQ(feed.lost().front().finished, base::quantity::ImageTilePassTotal());
}

// What a batch renders into: success, or a failure.
using Rendered = std::expected<void, base::core::Error>;

// A device of 1 ms per pass, which takes one pass at a time. Its first batch
// holds until the test releases it. It renders on a thread of its own.
class FastDevice {
 public:
  // Renders from `passes`. Its first batch fails, once released, when
  // `fails` says so.
  enum class Fails : std::uint8_t { kNo, kFirstBatch };

  FastDevice(PassCounter& passes, Fails fails) {
    size_.Rendered(PassCount(1), std::chrono::milliseconds(1));
    thread_ = std::jthread([this, &passes, fails] {
      static_cast<void>(passes.ForEachBatch(
          size_, log_, [this, fails](PassBatch /*batch*/) -> Rendered {
            if (std::exchange(first_, Batch::kLater) == Batch::kFirst) {
              holding_.count_down();
              release_.wait();
              if (fails == Fails::kFirstBatch) {
                return std::unexpected(base::core::Error(
                    base::core::ErrorCode::kUnavailable, "the launch failed"));
              }
            }
            return {};
          }));
    });
    holding_.wait();
  }

  // Lets the first batch end, and waits for the device to leave.
  void Release() {
    release_.count_down();
    thread_.join();
  }

  // The device's batches.
  [[nodiscard]] const BatchLog& log() const { return log_; }

 private:
  // Whether the next batch is the device's first.
  enum class Batch : std::uint8_t { kFirst, kLater };

  BatchSize size_ = BatchSize::Fixed(PassCount(1));
  BatchLog log_;
  Batch first_ = Batch::kFirst;
  std::latch holding_{1};
  std::latch release_{1};
  std::jthread thread_;
};

// The size of a device of 10 s per pass: far slower than FastDevice.
BatchSize SlowSize() {
  BatchSize size;
  size.Rendered(PassCount(1), std::chrono::seconds(10));
  return size;
}

// A slower device leaves a counter of its own to the faster device. The
// faster device holds its first pass. The slower one would render one of
// the 15 passes left in 10 s, while the faster renders all of them in
// 15 ms. So it takes none, and leaves the product.
TEST(PassCounterTest, ASlowerDeviceLeavesTheTailToTheFasterOne) {
  PassCounter passes(SampleCount(16));
  FastDevice fast(passes, FastDevice::Fails::kNo);
  BatchSize slow = SlowSize();
  BatchLog log;
  const Rendered rendered =
      passes.ForEachBatch(slow, log, [](PassBatch /*batch*/) -> Rendered {
        ADD_FAILURE() << "the slower device rendered a batch";
        return {};
      });
  fast.Release();

  EXPECT_TRUE(rendered.has_value());
  EXPECT_EQ(log.passes(), PassCount());
  EXPECT_EQ(fast.log().passes(), PassCount(16));
}

// On a feed, a device that steps aside does as one that finds no pass: it hands
// its film over, and waits. The slower device takes nothing of what the faster
// device renders, and leaves once the feed ends.
TEST(PassCounterTest, ARefusedBatchOnAFeedCountsAsNoneAtHand) {
  BlockFeed feed;
  feed.Give(BlockOf(Passes(0, 16)));
  PassCounter passes(SampleCount(16), feed);
  FastDevice fast(passes, FastDevice::Fails::kNo);
  std::atomic<int> idles{0};
  std::latch idled(1);
  BatchLog log;
  std::jthread slow([&] {
    BatchSize size = SlowSize();
    const Rendered rendered = passes.ForEachBatch(
        size, log, [](PassBatch /*batch*/) -> Rendered { return {}; },
        [&]() -> Rendered {
          if (idles.fetch_add(1) == 0) {
            idled.count_down();
          }
          return {};
        });
    EXPECT_TRUE(rendered.has_value());
  });
  idled.wait();
  feed.Give({});
  fast.Release();
  slow.join();

  EXPECT_EQ(log.passes(), PassCount());
  EXPECT_EQ(fast.log().passes(), PassCount(16));
}

// A device that stepped aside takes the passes once the faster device leaves.
// The faster device fails on its first pass. The slower device, alone, then
// takes the other 15.
TEST(PassCounterTest, ADeviceThatRefusedTakesOnceTheFasterLeaves) {
  BlockFeed feed;
  feed.Give(BlockOf(Passes(0, 16)));
  PassCounter passes(SampleCount(16), feed);
  FastDevice fast(passes, FastDevice::Fails::kFirstBatch);
  std::latch idled(1);
  std::atomic<int> idles{0};
  BatchLog log;
  std::jthread slow([&] {
    BatchSize size = SlowSize();
    const Rendered rendered = passes.ForEachBatch(
        size, log, [](PassBatch /*batch*/) -> Rendered { return {}; },
        [&]() -> Rendered {
          if (idles.fetch_add(1) == 0) {
            idled.count_down();
          }
          return {};
        });
    EXPECT_TRUE(rendered.has_value());
  });
  idled.wait();
  fast.Release();
  feed.Give({});
  slow.join();

  EXPECT_EQ(fast.log().passes(), PassCount());
  EXPECT_EQ(log.passes(), PassCount(15));
}

// A device that starts a product before the other device the counter
// expects takes one pass first, though its time asks for all 16. Then,
// still alone, it takes the other 15.
TEST(PassCounterTest, ADeviceAheadOfTheOthersTakesOnePassFirst) {
  PassCounter passes(SampleCount(16));
  passes.ExpectDevices(base::quantity::DeviceCount(2));
  BatchSize size;
  size.Rendered(PassCount(1), std::chrono::milliseconds(1));
  BatchLog log{base::quantity::BatchCount(16)};
  const Rendered rendered = passes.ForEachBatch(
      size, log, [](PassBatch /*batch*/) -> Rendered { return {}; });

  EXPECT_TRUE(rendered.has_value());
  ASSERT_EQ(log.records().size(), 2U);
  EXPECT_EQ(log.records().front().passes, PassCount(1));
  EXPECT_EQ(log.passes(), PassCount(16));
}

// Without a feed, a counter hands out the zones of the image, of the size the
// device asks for, each with every pass. An image of 600 image tiles gives a
// GPU zones of 256, 256 and 88 image tiles, and then nothing.
TEST(PassCounterTest, HandsOutZonesOfTheSizeAsked) {
  PassCounter passes(SampleCount(32));
  const product::Zone image{
      .first = base::quantity::ImageTileIndex(0),
      .end = base::quantity::ImageTileIndex(600),
  };
  std::vector<Block> blocks;
  for (Block block = passes.TryTakeBlock(
           image, {.image_tiles = product::kGpuZoneImageTiles});
       !block.IsEmpty();
       block = passes.TryTakeBlock(
           image, {.image_tiles = product::kGpuZoneImageTiles})) {
    blocks.push_back(block);
  }

  ASSERT_EQ(blocks.size(), 3U);
  EXPECT_EQ(blocks.at(0).zone.end, base::quantity::ImageTileIndex(256));
  EXPECT_EQ(blocks.at(1).zone.first, base::quantity::ImageTileIndex(256));
  EXPECT_EQ(blocks.at(2).zone.first, base::quantity::ImageTileIndex(512));
  EXPECT_EQ(blocks.at(2).zone.end, base::quantity::ImageTileIndex(600));
  EXPECT_EQ(blocks.at(2).passes.first, PassIndex(0));
  EXPECT_EQ(blocks.at(2).passes.end, PassIndex(32));
}

}  // namespace
}  // namespace umbra::contract::pass
