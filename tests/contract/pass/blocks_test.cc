// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the blocks of passes that a render node gets
// (include/umbra/contract/pass/blocks.h). An image has exactly the samples it
// asks for only when each pass goes to exactly one device of one render node. A
// pass goes through two hands: the coordinator node's counter cuts it into a
// block, and the render node's feed cuts it into a device's batch. The tests
// check that neither drops a pass or gives it twice. They also check that a
// device leaves an empty feed for another, and can come back.

#include "umbra/contract/pass/blocks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/batch_size.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::PassCount;
using base::quantity::PassIndex;
using base::quantity::ProductIndex;
using base::quantity::SampleCount;
using film::PassBatch;

// A prime, so that no batch or block size divides it.
constexpr SampleCount kSamplesPerPixel{997};
// The size of every device's batches. It is neither 1 nor a divisor of
// the block size.
constexpr PassCount kBatchSize{3};
// The number of devices on each machine.
constexpr std::size_t kDevicesPerMachine = 2;

// Lists the passes that `batches` hold, one by one, sorted.
std::vector<std::uint32_t> PassesOf(std::span<const PassBatch> batches) {
  std::vector<std::uint32_t> passes;
  for (const PassBatch& batch : batches) {
    for (PassIndex pass = batch.first; pass < batch.end; ++pass) {
      passes.push_back(pass.Value());
    }
  }
  std::ranges::sort(passes);
  return passes;
}

// The passes [first, end), as a block or a batch.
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

// The size of the blocks that the coordinator node hands out. It is neither 1
// nor a multiple of the batch size.
constexpr PassCount kBlockSize{7};

// A render node without the network. When its feed holds no passes, the render
// node takes a block from the coordinator node's counter, and gives it straight
// to the feed. It takes one block at a time, as a real one does. Once the
// counter has no pass left, the block is empty, and ends the feed.
class RenderNode {
 public:
  // A render node of the coordinator node whose counter is `passes`. The
  // counter outlives the render node.
  explicit RenderNode(PassCounter& passes)
      : coordinator_node_(&passes), passes_(kSamplesPerPixel, feed_) {}

  // Has its devices take every batch they can, each device on its own
  // thread. Each device records its batches in its vector of `batches`.
  // Meanwhile the render node asks for blocks on the calling thread.
  void Render(std::span<std::vector<PassBatch>> batches) {
    std::vector<std::jthread> devices;
    for (std::vector<PassBatch>& taken : batches) {
      devices.emplace_back([this, &taken] {
        BatchLog log;
        const auto rendered = passes_.ForEachBatch(
            BatchSize::Fixed(kBatchSize), log,
            [&taken](
                PassBatch batch) -> std::expected<void, base::core::Error> {
              taken.push_back(batch);
              return {};
            });
        EXPECT_TRUE(rendered.has_value());
      });
    }
    for (bool more = true; more;) {
      if (feed_.HasAtHand()) {
        std::this_thread::yield();
        continue;
      }
      const PassBatch block = coordinator_node_->Take(kBlockSize);
      feed_.Give(BlockOf(block));
      more = !block.IsEmpty();
    }
  }

 private:
  // The coordinator node's counter, which the render node cuts its blocks
  // from.
  PassCounter* coordinator_node_;
  // Feeds the devices from the coordinator node's blocks.
  BlockFeed feed_;
  // The counter that the devices take their batches from. feed_ feeds
  // it.
  PassCounter passes_;
};

// Every pass goes to exactly one device, across local devices and render
// nodes. Two local devices take batches straight from the counter. Two
// render nodes of two devices each take blocks from the same counter at
// the same time. Together, the batches hold passes 0 to 996, each once.
TEST(BlockFeedTest, HandsOutEveryPassOnceAcrossLocalDevicesAndRenderNodes) {
  PassCounter passes(kSamplesPerPixel);
  RenderNode first(passes);
  RenderNode second(passes);
  // The batches that each device took, by machine: the coordinator node's
  // machine, then render node 1, then render node 2.
  std::array<std::array<std::vector<PassBatch>, kDevicesPerMachine>, 3> taken;

  {
    std::vector<std::jthread> machines;
    machines.emplace_back([&passes, &local = taken.at(0)] {
      std::vector<std::jthread> devices;
      for (std::vector<PassBatch>& batches : local) {
        devices.emplace_back([&passes, &batches] {
          for (PassBatch batch = passes.Take(kBatchSize); !batch.IsEmpty();
               batch = passes.Take(kBatchSize)) {
            batches.push_back(batch);
          }
        });
      }
    });
    machines.emplace_back([&first, &taken] { first.Render(taken.at(1)); });
    machines.emplace_back([&second, &taken] { second.Render(taken.at(2)); });
  }

  std::vector<PassBatch> all;
  for (const auto& machine : taken) {
    for (const std::vector<PassBatch>& device : machine) {
      all.insert(all.end(), device.begin(), device.end());
    }
  }
  std::vector<std::uint32_t> expected(kSamplesPerPixel.Value());
  for (std::uint32_t pass = 0; pass < kSamplesPerPixel.Value(); ++pass) {
    expected.at(pass) = pass;
  }
  EXPECT_EQ(PassesOf(all), expected);
}

// A batch's first pass and end, as a pair that a test compares.
using Range = std::pair<std::uint32_t, std::uint32_t>;
Range RangeOf(PassBatch batch) {
  return {batch.first.Value(), batch.end.Value()};
}

// The end of a block cuts a batch short, and the next batch is whole
// again. A device sizes its batches by the time it measures. Here a pass
// takes 10 ms, so 10 passes fill the target of 100 ms. The blocks are
// [0, 14) and [20, 32). The batches go this way:
//
// 1. The first batch holds one pass, since the device has measured
//    nothing yet.
// 2. The second batch holds 10 passes.
// 3. The end of the first block cuts the third batch to 3 passes. The
//    batch never joins the next block.
// 4. The fourth batch holds 10 passes again. The cut batch measured the
//    same time per pass.
// 5. The end of the second block cuts the last batch to 2 passes.
TEST(BlockFeedTest, TheEndOfABlockCutsABatchSizedByItsTime) {
  BlockFeed feed;
  feed.Give(BlockOf(Passes(0, 14)));
  feed.Give(BlockOf(Passes(20, 32)));
  EXPECT_EQ(feed.AtHand(), PassCount(26));
  BatchSize size;
  std::vector<Range> batches;
  for (int taken = 0; taken < 5; ++taken) {
    const PassBatch batch =
        feed.Take(size.Next({.left = feed.AtHand(),
                             .devices = base::quantity::DeviceCount(1),
                             .others = {}}));
    size.Rendered(batch.size(),
                  std::chrono::milliseconds(10) * batch.size().Value());
    batches.push_back(RangeOf(batch));
  }
  EXPECT_EQ(batches, (std::vector<Range>{
                         {0, 1}, {1, 11}, {11, 14}, {20, 30}, {30, 32}}));
}

// A device leaves an empty feed while another feed of the frame holds
// passes, and comes back once its feed gets a block. The feeds of one
// frame's products share a board of the passes that each feed holds. The
// test goes this way:
//
// 1. The first feed hands out its one pass, and then holds none.
// 2. A device waits on the first feed. The second feed gets 2 passes, and
//    a nudge wakes the device. The device takes nothing, without waiting,
//    and the first feed is not over.
// 3. The first feed gets a block again, and the device takes it.
// 4. Only an empty block ends the first feed for good.
TEST(BlockFeedTest, ADeviceLeavesAnEmptyFeedForAnotherAndComesBack) {
  FeedBoard board;
  BlockFeed first(&board, ProductIndex(0));
  BlockFeed second(&board, ProductIndex(1));
  first.Give(BlockOf(Passes(0, 1)));
  EXPECT_EQ(RangeOf(first.Take(PassCount(4))), (Range{0, 1}));
  EXPECT_FALSE(first.HasAtHand());

  PassBatch left = Passes(9, 9);
  {
    const std::jthread device([&] { left = first.Take(PassCount(4)); });
    second.Give(BlockOf(Passes(0, 2)));
    first.Nudge();
  }
  EXPECT_TRUE(left.IsEmpty());
  EXPECT_FALSE(first.IsOver());
  EXPECT_TRUE(second.HasAtHand());
  EXPECT_EQ(RangeOf(second.Take(PassCount(4))), (Range{0, 2}));

  first.Give(BlockOf(Passes(1, 2)));
  EXPECT_TRUE(first.HasAtHand());
  EXPECT_EQ(RangeOf(first.Take(PassCount(4))), (Range{1, 2}));
  first.Give(BlockOf(Passes(0, 0)));
  EXPECT_TRUE(first.Take(PassCount(4)).IsEmpty());
  EXPECT_TRUE(first.IsOver());
}

// A device that does nothing before it waits.
class NoIdle final : public FeedIdle {
 public:
  void BeforeWait() override {}
};

// The image tiles [first, end), as a zone.
product::Zone TilesOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The devices of a render node take zones of the blocks it holds: the first
// image tiles of the first block, as many as each one's limit lets, with every
// pass of the block. The rest of the block stays at hand for the others. A
// block of 10 image tiles of 8 passes holds 80 passes of image tiles. Work of
// 24 covers 3 image tiles, a limit of 2 image tiles gives 2, and no limit the
// 5 left. The feed counts the block's 8 passes as taken once its last image
// tile is.
TEST(BlockFeedTest, ADeviceTakesTheZoneOfTheFirstBlockThatItsLimitLets) {
  BlockFeed feed;
  feed.Give({.zone = TilesOf(0, 10), .passes = Passes(0, 8)});
  EXPECT_EQ(feed.WorkAtHand(), base::quantity::ImageTilePassTotal(80));
  NoIdle idle;

  const Block first = feed.TakeBlock(
      TilesOf(0, 10), {.work = base::quantity::ImageTilePassTotal(24)}, idle);
  EXPECT_EQ(first.zone, TilesOf(0, 3));
  EXPECT_EQ(first.passes.end, PassIndex(8));
  EXPECT_EQ(feed.WorkAtHand(), base::quantity::ImageTilePassTotal(56));
  EXPECT_EQ(feed.AtHand(), PassCount(8));
  EXPECT_EQ(
      feed.TryTakeBlock({.image_tiles = base::quantity::ImageTileCount(2)})
          .zone,
      TilesOf(3, 5));
  EXPECT_EQ(feed.TryTakeBlock({}).zone, TilesOf(5, 10));
  EXPECT_EQ(feed.WorkAtHand(), base::quantity::ImageTilePassTotal());
  EXPECT_EQ(feed.AtHand(), PassCount());
  EXPECT_EQ(feed.taken(), base::quantity::PassTotal(8));
  EXPECT_TRUE(feed.TryTakeBlock({}).IsEmpty());
}

// A counter without a feed hands out the image tiles of the image in zones as
// large as each limit lets, with every pass. A resumed counter with gaps hands
// out the image tiles once per missing range. Of 4 image tiles of passes 0 and
// 3, missing from a product of 4 passes that holds 1 and 2, a limit of 3 image
// tiles gives 3 image tiles of pass 0, then the last image tile of pass 0, and
// the work at hand counts what is left.
TEST(PassCounterZoneTest, HandsOutTheImageTilesInZonesAsLargeAsTheLimitLets) {
  PassCounter counter(SampleCount(4), film::PassRanges{Passes(1, 3)}, nullptr);
  const product::Zone image = TilesOf(0, 4);
  EXPECT_EQ(counter.WorkAtHand(image), base::quantity::ImageTilePassTotal(8));
  const ZoneLimit three{.image_tiles = base::quantity::ImageTileCount(3)};
  const Block first = counter.TryTakeBlock(image, three);
  EXPECT_EQ(first.zone, TilesOf(0, 3));
  EXPECT_EQ(first.passes.first, PassIndex(0));
  EXPECT_EQ(first.passes.end, PassIndex(1));
  EXPECT_EQ(counter.WorkAtHand(image), base::quantity::ImageTilePassTotal(5));
  EXPECT_EQ(counter.TryTakeBlock(image, three).zone, TilesOf(3, 4));
  const Block last = counter.TryTakeBlock(image, {});
  EXPECT_EQ(last.zone, TilesOf(0, 4));
  EXPECT_EQ(last.passes.first, PassIndex(3));
  EXPECT_TRUE(counter.TryTakeBlock(image, {}).IsEmpty());
  EXPECT_EQ(counter.WorkAtHand(image), base::quantity::ImageTilePassTotal());
}

}  // namespace
}  // namespace umbra::contract::pass
