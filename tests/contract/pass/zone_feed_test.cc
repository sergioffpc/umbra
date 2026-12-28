// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the zones of image tiles that a render node gets
// (include/umbra/contract/pass/zone_feed.h). An image has exactly the samples
// it asks for only when each image tile goes, with every pass, to exactly one
// device of one render node. An image tile goes through two hands: the
// coordinator node's counter cuts it into a zone, and the render node's feed
// cuts it into a device's zone. The tests check that neither drops an image
// tile or gives it twice, and that a zone never joins two zones. They also
// check that a device leaves an empty feed for another, and can come back.

#include "umbra/contract/pass/zone_feed.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::ImageTileCount;
using base::quantity::ImageTileIndex;
using base::quantity::ImageTilePassTotal;
using base::quantity::PassIndex;
using base::quantity::ProductIndex;
using base::quantity::SampleCount;
using film::PassBatch;

// The passes of every image tile.
constexpr SampleCount kSamplesPerPixel{8};
// A prime number of image tiles, so that no zone or zone size divides it.
constexpr std::uint32_t kImageTiles = 997;
// The size of every device's zones. It is neither 1 nor a divisor of the zone
// size.
constexpr ImageTileCount kZoneSize{3};
// The size of the zones that the coordinator node hands out. It is neither 1
// nor a multiple of the zone size.
constexpr ImageTileCount kHandedZoneSize{7};
// The number of devices on each machine.
constexpr std::size_t kDevicesPerMachine = 2;

// The image tiles [first, end), as a zone.
product::Zone TilesOf(std::uint32_t first, std::uint32_t end) {
  return {.first = ImageTileIndex(first), .end = ImageTileIndex(end)};
}

// The image of the tests.
constexpr product::Zone kImage{
    .first = ImageTileIndex(0),
    .end = ImageTileIndex(kImageTiles),
};

// The passes [first, end).
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The image tiles of a zone of one image tile.
constexpr product::Zone kZone{
    .first = ImageTileIndex(0),
    .end = ImageTileIndex(1),
};

// `passes` as a zone of kZone.
TakenZone TakenOf(PassBatch passes) {
  return {.zone = kZone, .passes = passes};
}

// A device that does nothing before it waits.
class NoIdle final : public FeedIdle {
 public:
  void BeforeWait() override {}
};

// Lists the image tiles that `zones` hold, one by one, sorted. Each zone must
// hold every pass.
std::vector<std::uint32_t> ImageTilesOf(std::span<const TakenZone> zones) {
  std::vector<std::uint32_t> tiles;
  for (const TakenZone& zone : zones) {
    EXPECT_EQ(zone.passes.first, PassIndex(0));
    EXPECT_EQ(zone.passes.end, PassIndex(kSamplesPerPixel.Value()));
    for (ImageTileIndex tile = zone.zone.first; tile < zone.zone.end; ++tile) {
      tiles.push_back(tile.Value());
    }
  }
  std::ranges::sort(tiles);
  return tiles;
}

// A render node without the network. When its feed holds no work, the render
// node takes a zone from the coordinator node's counter, and gives it straight
// to the feed. It takes one zone at a time, as a real one does. Once the
// counter has no image tile left, the zone is empty, and ends the feed.
class RenderNode {
 public:
  // A render node of the coordinator node whose counter is `passes`. The
  // counter outlives the render node.
  explicit RenderNode(ImageTileCounter& passes)
      : coordinator_node_(&passes), passes_(kSamplesPerPixel, feed_) {}

  // Has its devices take every zone they can, each device on its own thread.
  // Each device records its zones in its vector of `zones`. Meanwhile the
  // render node asks for zones on the calling thread.
  void Render(std::span<std::vector<TakenZone>> zones) {
    std::vector<std::jthread> devices;
    for (std::vector<TakenZone>& taken : zones) {
      devices.emplace_back([this, &taken] {
        NoIdle idle;
        const ZoneLimit limit{.image_tiles = kZoneSize};
        for (TakenZone zone = passes_.TakeZone(kImage, limit, idle);
             !zone.IsEmpty(); zone = passes_.TakeZone(kImage, limit, idle)) {
          taken.push_back(zone);
        }
      });
    }
    for (bool more = true; more;) {
      if (feed_.WorkAtHand() > ImageTilePassTotal()) {
        std::this_thread::yield();
        continue;
      }
      const TakenZone taken = coordinator_node_->TryTakeZone(
          kImage, {.image_tiles = kHandedZoneSize});
      feed_.Give(taken);
      more = !taken.IsEmpty();
    }
  }

 private:
  // The coordinator node's counter, which the render node cuts its zones
  // from.
  ImageTileCounter* coordinator_node_;
  // Feeds the devices from the coordinator node's zones.
  ZoneFeed feed_;
  // The counter that the devices take their zones from. feed_ feeds it.
  ImageTileCounter passes_;
};

// Every image tile goes to exactly one device, across local devices and render
// nodes. Two local devices take zones straight from the counter. Two render
// nodes of two devices each take zones from the same counter at the same
// time. Together, the zones hold image tiles 0 to 996, each once, with every
// pass.
TEST(ZoneFeedTest, HandsOutEveryImageTileOnceAcrossLocalDevicesAndRenderNodes) {
  ImageTileCounter passes(kSamplesPerPixel);
  RenderNode first(passes);
  RenderNode second(passes);
  // The zones that each device took, by machine: the coordinator node's
  // machine, then render node 1, then render node 2.
  std::array<std::array<std::vector<TakenZone>, kDevicesPerMachine>, 3> taken;

  {
    std::vector<std::jthread> machines;
    machines.emplace_back([&passes, &local = taken.at(0)] {
      std::vector<std::jthread> devices;
      for (std::vector<TakenZone>& zones : local) {
        devices.emplace_back([&passes, &zones] {
          const ZoneLimit limit{.image_tiles = kZoneSize};
          for (TakenZone zone = passes.TryTakeZone(kImage, limit);
               !zone.IsEmpty(); zone = passes.TryTakeZone(kImage, limit)) {
            zones.push_back(zone);
          }
        });
      }
    });
    machines.emplace_back([&first, &taken] { first.Render(taken.at(1)); });
    machines.emplace_back([&second, &taken] { second.Render(taken.at(2)); });
  }

  std::vector<TakenZone> all;
  for (const auto& machine : taken) {
    for (const std::vector<TakenZone>& device : machine) {
      all.insert(all.end(), device.begin(), device.end());
    }
  }
  std::vector<std::uint32_t> expected(kImageTiles);
  for (std::uint32_t tile = 0; tile < kImageTiles; ++tile) {
    expected.at(tile) = tile;
  }
  EXPECT_EQ(ImageTilesOf(all), expected);
}

// A batch's first pass and end, as a pair that a test compares.
using Range = std::pair<std::uint32_t, std::uint32_t>;
Range RangeOf(PassBatch batch) {
  return {batch.first.Value(), batch.end.Value()};
}

// A device's zone never spans two zones that the coordinator node handed out:
// the end of a handed zone cuts it short. Of the handed zones [0, 3) and
// [3, 8), with no limit, the device takes the first whole, then the second.
TEST(ZoneFeedTest, TheEndOfAHandedZoneCutsAZone) {
  ZoneFeed feed;
  feed.Give({.zone = TilesOf(0, 3), .passes = Passes(0, 8)});
  feed.Give({.zone = TilesOf(3, 8), .passes = Passes(0, 8)});
  EXPECT_EQ(feed.WorkAtHand(), ImageTilePassTotal(64));
  EXPECT_EQ(feed.TryTakeZone({}).zone, TilesOf(0, 3));
  EXPECT_EQ(feed.TryTakeZone({}).zone, TilesOf(3, 8));
  EXPECT_TRUE(feed.TryTakeZone({}).IsEmpty());
}

// A device leaves an empty feed while another feed of the frame holds work,
// and comes back once its feed gets a zone. The feeds of one frame's products
// share a board of the work that each feed holds. The test goes this way:
//
// 1. The first feed hands out its one image tile, and then holds none.
// 2. A device waits on the first feed. The second feed gets a zone, and a
//    nudge wakes the device. The device takes nothing, without waiting, and
//    the first feed is not over.
// 3. The first feed gets a zone again, and the device takes it.
// 4. Only an empty zone ends the first feed for good.
TEST(ZoneFeedTest, ADeviceLeavesAnEmptyFeedForAnotherAndComesBack) {
  FeedBoard board;
  ZoneFeed first(&board, ProductIndex(0));
  ZoneFeed second(&board, ProductIndex(1));
  NoIdle idle;
  first.Give(TakenOf(Passes(0, 1)));
  EXPECT_EQ(RangeOf(first.TakeZone(kZone, {}, idle).passes), (Range{0, 1}));
  EXPECT_EQ(first.WorkAtHand(), ImageTilePassTotal());

  TakenZone left = TakenOf(Passes(9, 10));
  {
    const std::jthread device([&] {
      NoIdle device_idle;
      left = first.TakeZone(kZone, {}, device_idle);
    });
    second.Give(TakenOf(Passes(0, 2)));
    first.Nudge();
  }
  EXPECT_TRUE(left.IsEmpty());
  EXPECT_FALSE(first.IsOver());
  EXPECT_GT(second.WorkAtHand(), ImageTilePassTotal());
  EXPECT_EQ(RangeOf(second.TakeZone(kZone, {}, idle).passes), (Range{0, 2}));

  first.Give(TakenOf(Passes(1, 2)));
  EXPECT_GT(first.WorkAtHand(), ImageTilePassTotal());
  EXPECT_EQ(RangeOf(first.TakeZone(kZone, {}, idle).passes), (Range{1, 2}));
  first.Give({});
  EXPECT_TRUE(first.TakeZone(kZone, {}, idle).IsEmpty());
  EXPECT_TRUE(first.IsOver());
}

// The devices of a render node take zones of the zones it holds: the first
// image tiles of the first zone, as many as each one's limit lets, with every
// pass of the zone. The rest of the zone stays at hand for the others. A
// zone of 10 image tiles of 8 passes holds 80 passes of image tiles. Work of
// 24 covers 3 image tiles, a limit of 2 image tiles gives 2, and no limit the
// 5 left. The feed counts each image tile as taken once a device takes it.
TEST(ZoneFeedTest, ADeviceTakesTheZoneOfTheFirstZoneThatItsLimitLets) {
  ZoneFeed feed;
  feed.Give({.zone = TilesOf(0, 10), .passes = Passes(0, 8)});
  EXPECT_EQ(feed.WorkAtHand(), ImageTilePassTotal(80));
  NoIdle idle;

  const TakenZone first =
      feed.TakeZone(TilesOf(0, 10), {.work = ImageTilePassTotal(24)}, idle);
  EXPECT_EQ(first.zone, TilesOf(0, 3));
  EXPECT_EQ(first.passes.end, PassIndex(8));
  EXPECT_EQ(feed.WorkAtHand(), ImageTilePassTotal(56));
  EXPECT_EQ(feed.taken(), ImageTileCount(3));
  EXPECT_EQ(feed.TryTakeZone({.image_tiles = ImageTileCount(2)}).zone,
            TilesOf(3, 5));
  EXPECT_EQ(feed.TryTakeZone({}).zone, TilesOf(5, 10));
  EXPECT_EQ(feed.WorkAtHand(), ImageTilePassTotal());
  EXPECT_EQ(feed.taken(), ImageTileCount(10));
  EXPECT_TRUE(feed.TryTakeZone({}).IsEmpty());
}

}  // namespace
}  // namespace umbra::contract::pass
