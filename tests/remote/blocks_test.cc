// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the blocks of passes a distributed render hands out (see
// include/umbra/remote/blocks.h). A distributed render renders exactly its
// samples per pixel only if every pass of the product's counter goes to
// exactly one device of one machine: the coordinator's devices take
// batches straight from the counter, while each render node's devices take
// theirs from the blocks its feed asks the coordinator for, cut from the
// same counter.

#include "umbra/remote/blocks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

namespace umbra::remote {
namespace {

using device::PassBatch;

// A prime, so that no batch or block size divides it.
constexpr std::uint32_t kSamplesPerPixel = 997;
// The size of every device's batches; neither 1 nor a divisor of blocks.
constexpr std::uint32_t kBatchSize = 3;
// The devices of each machine.
constexpr std::size_t kDevicesPerMachine = 2;

// The passes `batches` hold, one by one, sorted.
std::vector<std::uint32_t> PassesOf(std::span<const PassBatch> batches) {
  std::vector<std::uint32_t> passes;
  for (const PassBatch& batch : batches) {
    for (std::uint32_t pass = batch.first; pass < batch.end; ++pass) {
      passes.push_back(pass);
    }
  }
  std::ranges::sort(passes);
  return passes;
}

// A render node, without the network: its feed's requests go straight to the
// coordinator's counter, whose block goes straight back to the feed.
//
// The blocks answer the requests in the order the counter cut them, as
// they would over the render node's one connection to the coordinator.
// The requests come from the devices' threads, and a feed holding nothing
// while its request awaits its block asks once more (see
// include/umbra/remote/blocks.h): two requests may be out at once. Once the
// counter runs out, the second one's answer is empty, which ends the feed,
// and a block that arrives after it is dropped; so were the answers given
// in another order than the cuts, the first one's passes would be cut from
// the counter and never handed out.
class RenderNode {
 public:
  // A render node of the coordinator whose counter is `passes`.
  explicit RenderNode(device::PassCounter& passes)
      : feed_(kDevicesPerMachine,
              [this, &passes](std::uint32_t wanted, std::uint64_t /*taken*/) {
                const std::scoped_lock connection(connection_);
                feed_.Give(passes.Take(std::max(wanted, 1U)));
              }),
        passes_(kSamplesPerPixel, feed_) {}

  // Has its devices take every batch they can, each on a thread of its
  // own, recording them in `batches`, one vector per device.
  void Render(std::span<std::vector<PassBatch>> batches) {
    feed_.Start();
    std::vector<std::jthread> devices;
    for (std::vector<PassBatch>& taken : batches) {
      devices.emplace_back([this, &taken] {
        device::BatchLog log;
        const auto rendered = passes_.ForEachBatch(
            kBatchSize, log,
            [&taken](PassBatch batch) -> std::expected<void, core::Error> {
              taken.push_back(batch);
              return {};
            });
        EXPECT_TRUE(rendered.has_value());
      });
    }
  }

 private:
  // Held from a block's cut to its giving, so that each request is
  // answered whole before the next: the order of the connection.
  std::mutex connection_;
  // Feeds the devices from the coordinator's blocks.
  BlockFeed feed_;
  // The counter the devices take their batches from, fed by feed_.
  device::PassCounter passes_;
};

TEST(BlockFeedTest, HandsOutEveryPassOnceAcrossLocalDevicesAndRenderNodes) {
  device::PassCounter passes(kSamplesPerPixel);
  RenderNode first(passes);
  RenderNode second(passes);
  // Per machine, the batches each device took: the coordinator's, then
  // render node 1's and render node 2's.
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
  std::vector<std::uint32_t> expected(kSamplesPerPixel);
  for (std::uint32_t pass = 0; pass < kSamplesPerPixel; ++pass) {
    expected.at(pass) = pass;
  }
  EXPECT_EQ(PassesOf(all), expected);
}

// A batch's first pass and end, as a test compares them.
using Range = std::pair<std::uint32_t, std::uint32_t>;
Range RangeOf(PassBatch batch) { return {batch.first, batch.end}; }

// The feeds of one frame's products share a board of the passes each holds:
// a device whose feed holds nothing leaves it, without waiting, while
// another feed of the frame holds passes, and goes back to it once it is
// given a block again, which it takes then. Only an empty block ends a
// feed for good.
TEST(BlockFeedTest, ADeviceLeavesAnEmptyFeedForAnotherAndComesBack) {
  const BlockRequester none = [](std::uint32_t, std::uint64_t) {};
  FeedBoard board;
  BlockFeed first(1, none, &board, 0);
  BlockFeed second(1, none, &board, 1);
  first.Give({.first = 0, .end = 1});
  EXPECT_EQ(RangeOf(first.Take(4)), (Range{0, 1}));
  EXPECT_FALSE(first.HasAtHand());

  PassBatch left{.first = 9, .end = 9};
  {
    const std::jthread device([&] { left = first.Take(4); });
    second.Give({.first = 0, .end = 2});
    first.Nudge();
  }
  EXPECT_TRUE(left.IsEmpty());
  EXPECT_FALSE(first.IsOver());
  EXPECT_TRUE(second.HasAtHand());
  EXPECT_EQ(RangeOf(second.Take(4)), (Range{0, 2}));

  first.Give({.first = 1, .end = 2});
  EXPECT_TRUE(first.HasAtHand());
  EXPECT_EQ(RangeOf(first.Take(4)), (Range{1, 2}));
  first.Give({.first = 0, .end = 0});
  EXPECT_TRUE(first.Take(4).IsEmpty());
  EXPECT_TRUE(first.IsOver());
}

}  // namespace
}  // namespace umbra::remote
