// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the counter that devices take their zones of image tiles from
// (include/umbra/contract/pass/image_tile_counter.h). Every image tile has to
// be handed out once, with every pass, and no image tile twice. So these have
// to hold:
//
// - Without a feed, the counter cuts the image into zones of the size each
//   device asks for, in the order of the image tiles, and says once it has
//   handed out every image tile.
// - Its work at hand is the passes of the image tiles it has yet to hand out.
// - A stopped counter hands out nothing more.

#include "umbra/contract/pass/image_tile_counter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::ImageTileCount;
using base::quantity::ImageTileIndex;
using base::quantity::PassIndex;
using base::quantity::SampleCount;

// An image of `image_tiles` image tiles, from the first.
product::Zone ImageOf(std::uint32_t image_tiles) {
  return {.first = ImageTileIndex(0), .end = ImageTileIndex(image_tiles)};
}

// Without a feed, a counter hands out the zones of the image, of the size the
// device asks for, each with every pass. An image of 600 image tiles gives a
// GPU zones of 256, 256 and 88 image tiles, and then nothing: it has handed
// out every image tile.
TEST(ImageTileCounterTest, HandsOutZonesOfTheSizeAsked) {
  ImageTileCounter passes(SampleCount(32));
  const product::Zone image = ImageOf(600);
  std::vector<TakenZone> blocks;
  EXPECT_FALSE(passes.HasHandedOutEveryImageTile());
  for (TakenZone block = passes.TryTakeZone(
           image, {.image_tiles = product::kGpuZoneImageTiles});
       !block.IsEmpty();
       block = passes.TryTakeZone(
           image, {.image_tiles = product::kGpuZoneImageTiles})) {
    blocks.push_back(block);
  }

  EXPECT_TRUE(passes.HasHandedOutEveryImageTile());
  ASSERT_EQ(blocks.size(), 3U);
  EXPECT_EQ(blocks.at(0).zone.end, ImageTileIndex(256));
  EXPECT_EQ(blocks.at(1).zone.first, ImageTileIndex(256));
  EXPECT_EQ(blocks.at(2).zone.first, ImageTileIndex(512));
  EXPECT_EQ(blocks.at(2).zone.end, ImageTileIndex(600));
  EXPECT_EQ(blocks.at(2).passes.first, PassIndex(0));
  EXPECT_EQ(blocks.at(2).passes.end, PassIndex(32));
}

// Devices that take at once take no image tile twice. Two devices that take
// one image tile at a time from an image of 4 get 4 different ones.
TEST(ImageTileCounterTest, HandsOutEachImageTileOnce) {
  ImageTileCounter passes(SampleCount(8));
  const product::Zone image = ImageOf(4);
  const ZoneLimit one{.image_tiles = ImageTileCount(1)};
  std::vector<ImageTileIndex> firsts;
  for (TakenZone block = passes.TryTakeZone(image, one); !block.IsEmpty();
       block = passes.TryTakeZone(image, one)) {
    EXPECT_EQ(block.zone.size(), ImageTileCount(1));
    firsts.push_back(block.zone.first);
  }

  EXPECT_EQ(firsts, (std::vector<ImageTileIndex>{
                        ImageTileIndex(0), ImageTileIndex(1), ImageTileIndex(2),
                        ImageTileIndex(3)}));
}

// The work at hand of a counter without a feed is the passes of the image
// tiles it has yet to hand out. Of an image of 10 image tiles of 8 passes, it
// is 80 at first, and 56 once a zone of 3 is out.
TEST(ImageTileCounterTest, SaysTheWorkLeftAtHand) {
  ImageTileCounter passes(SampleCount(8));
  const product::Zone image = ImageOf(10);
  EXPECT_EQ(passes.WorkAtHand(image), base::quantity::ImageTilePassTotal(80));
  const TakenZone block =
      passes.TryTakeZone(image, {.image_tiles = ImageTileCount(3)});
  EXPECT_EQ(block.zone.size(), ImageTileCount(3));
  EXPECT_EQ(passes.WorkAtHand(image), base::quantity::ImageTilePassTotal(56));
}

// A stopped counter hands out nothing more, though image tiles are left.
TEST(ImageTileCounterTest, AStoppedCounterHandsOutNothing) {
  ImageTileCounter passes(SampleCount(8));
  passes.Stop();
  EXPECT_TRUE(passes.TryTakeZone(ImageOf(10), {}).IsEmpty());
  EXPECT_FALSE(passes.HasHandedOutEveryImageTile());
}

}  // namespace
}  // namespace umbra::contract::pass
