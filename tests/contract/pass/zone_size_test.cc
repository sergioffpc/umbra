// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how large a zone a device takes from the work at hand
// (include/umbra/contract/pass/zone_size.h). The tests count work in passes of
// image tiles, and time it per pass of an image tile. They check that:
//
// - a device that has measured nothing takes its first zone by image tiles;
// - a device alone takes all it is given;
// - beside other devices, a device takes its share by rate of the work at
//   hand (include/umbra/contract/pass/share_by_rate.h): one part in 2D until
//   every device shows a time, then half of its part by the rates;
// - a slower device takes less than a faster one, and never less than one
//   image tile;
// - a device that asks with no work at hand, beside others, takes one image
//   tile of the zone that arrives next;
// - the time per pass of an image tile is a moving average of what the device
//   measured, and lasts from product to product.

#include "umbra/contract/pass/zone_size.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <initializer_list>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/pass/takers.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::ImageTileCount;
using base::quantity::ImageTilePassTotal;
using base::quantity::PassCount;
using base::quantity::PixelCount;
using base::quantity::SampleTotal;
using std::chrono::milliseconds;

// A device of 8 threads, whose image tiles hold 256 pixels.
ZoneSize EightThreads() { return ZoneSize(ImageTileCount(8), PixelCount(256)); }

// A device of 8 threads that renders a pass of an image tile in `time`: it
// measured 256 samples, one pass of one image tile, in that time.
ZoneSize Timed(std::chrono::duration<double> time) {
  ZoneSize size = EightThreads();
  size.Rendered(SampleTotal(256), time);
  return size;
}

// The work of `left` passes of image tiles shared with `others`.
SharedWork Shared(std::uint64_t left, const OtherTakers& others = {}) {
  return {.left = ImageTilePassTotal(left), .others = others};
}

// The other devices, one of each time per pass of an image tile. The rate of
// each is one over its time.
OtherTakers Others(std::initializer_list<std::chrono::duration<double>> times) {
  OtherTakers others;
  for (const std::chrono::duration<double> time : times) {
    others.count += TakerCount(1);
    others.rated += TakerCount(1);
    others.rate_together += WorkRate(1.0 / time.count());
  }
  return others;
}

// `count` other devices that show no time yet.
OtherTakers Untimed(std::uint32_t count) {
  return {
      .count = TakerCount(count), .rated = TakerCount(), .rate_together = {}};
}

// A device that has measured nothing takes one image tile for each of its
// threads, and no limit of work.
TEST(ZoneSizeTest, TheFirstZoneIsAnImageTileForEachThread) {
  const ZoneLimit limit = EightThreads().Next(Shared(1000));
  EXPECT_EQ(limit.image_tiles, ImageTileCount(8));
  EXPECT_EQ(limit.work, kAllWork);
}

// A device alone takes all the work at hand: no other device waits for it.
TEST(ZoneSizeTest, ADeviceAloneTakesAllItIsGiven) {
  const ZoneLimit limit = Timed(milliseconds(1)).Next(Shared(1000));
  EXPECT_EQ(limit.image_tiles, kAllImageTiles);
  EXPECT_EQ(limit.work, kAllWork);
}

// While other devices show no time, a device takes one part in 2D of the work
// at hand, rounded up. Of 1000 passes of image tiles and 2 devices, that is
// 250.
TEST(ZoneSizeTest, TakesOnePartInTwoDBeforeTheOthersShowATime) {
  const ZoneLimit limit = Timed(milliseconds(1)).Next(Shared(1000, Untimed(1)));
  EXPECT_EQ(limit.image_tiles, kAllImageTiles);
  EXPECT_EQ(limit.work, ImageTilePassTotal(250));
}

// Once every device shows a time, a device takes its share by the rates. A
// device of 1 ms per pass of an image tile beside one of 3 ms renders 3 of
// every 4: its part of 1000 is 750, and it takes half of it, 375. The other
// renders 1 of every 4: its part is 250, and it takes 125.
TEST(ZoneSizeTest, TakesItsShareByTheRates) {
  EXPECT_EQ(
      Timed(milliseconds(1)).Next(Shared(1000, Others({milliseconds(3)}))).work,
      ImageTilePassTotal(375));
  EXPECT_EQ(
      Timed(milliseconds(3)).Next(Shared(1000, Others({milliseconds(1)}))).work,
      ImageTilePassTotal(125));
}

// Two devices of one speed take the same: a quarter of the work at hand each.
TEST(ZoneSizeTest, TwoDevicesOfOneSpeedTakeTheSame) {
  const ZoneLimit one =
      Timed(milliseconds(2)).Next(Shared(1000, Others({milliseconds(2)})));
  const ZoneLimit other =
      Timed(milliseconds(2)).Next(Shared(1000, Others({milliseconds(2)})));
  EXPECT_EQ(one.work, ImageTilePassTotal(250));
  EXPECT_EQ(other.work, one.work);
}

// A slower device takes less, and never nothing. At 3 ms beside 1 ms, with 2
// passes of image tiles at hand, its share is a quarter of a pass, and it
// takes one. A zone cut by that limit holds one image tile, even of image
// tiles of 64 passes each.
TEST(ZoneSizeTest, ASlowerDeviceStillTakesOneImageTile) {
  const ZoneLimit limit =
      Timed(milliseconds(3)).Next(Shared(2, Others({milliseconds(1)})));
  EXPECT_EQ(limit.work, ImageTilePassTotal(1));
  EXPECT_EQ(limit.Of(ImageTileCount(2), PassCount(1)), ImageTileCount(1));
  EXPECT_EQ(limit.Of(ImageTileCount(2), PassCount(64)), ImageTileCount(1));
}

// A device may ask while no work is at hand, and other devices take: its
// render node's feed is empty until the next zone arrives. Its share of
// nothing is the least share, one pass of an image tile. So of a zone of 48
// image tiles of 64 passes each that arrives next, it takes one image tile.
// It is so beside devices with times, and beside devices without.
TEST(ZoneSizeTest, ADeviceWithNoWorkAtHandTakesOneImageTile) {
  const ZoneLimit timed =
      Timed(milliseconds(1)).Next(Shared(0, Others({milliseconds(1)})));
  EXPECT_EQ(timed.image_tiles, kAllImageTiles);
  EXPECT_EQ(timed.work, ImageTilePassTotal(1));
  EXPECT_EQ(timed.Of(ImageTileCount(48), PassCount(64)), ImageTileCount(1));
  const ZoneLimit untimed = Timed(milliseconds(1)).Next(Shared(0, Untimed(2)));
  EXPECT_EQ(untimed.work, ImageTilePassTotal(1));
  EXPECT_EQ(untimed.Of(ImageTileCount(48), PassCount(64)), ImageTileCount(1));
}

// The time per pass of an image tile is a moving average, half of the way to
// each new measure, and counts per sample: 512 samples, two passes of an
// image tile of 256 pixels, in 4 ms make 2 ms. From 2 ms, 256 samples in 6 ms
// take it to 4 ms.
TEST(ZoneSizeTest, TheTimeIsAMovingAverageOfTheMeasures) {
  ZoneSize size = EightThreads();
  EXPECT_FALSE(size.ImageTilePassTime().has_value());
  size.Rendered(SampleTotal(512), milliseconds(4));
  ASSERT_TRUE(size.ImageTilePassTime().has_value());
  EXPECT_DOUBLE_EQ(size.ImageTilePassTime()->count(), 0.002);
  size.Rendered(SampleTotal(256), milliseconds(6));
  EXPECT_DOUBLE_EQ(size.ImageTilePassTime()->count(), 0.004);
}

// A device that starts a product before the other devices have joined takes
// its first zone by image tiles: it cannot tell how fast they will be. Once
// it has measured a step of the product, it takes its share.
TEST(ZoneSizeTest, ADeviceAheadOfTheOthersTakesItsFirstZoneByImageTiles) {
  ZoneSize size = Timed(milliseconds(1));
  size.Begin();
  const SharedWork ahead{.left = ImageTilePassTotal(1000),
                         .others = {},
                         .company = Company::kToCome};
  const ZoneLimit limit = size.Next(ahead);
  EXPECT_EQ(limit.image_tiles, ImageTileCount(8));
  EXPECT_EQ(limit.work, kAllWork);
  size.Rendered(SampleTotal(256), milliseconds(1));
  EXPECT_EQ(size.Next(ahead).image_tiles, kAllImageTiles);
  EXPECT_EQ(size.Next(ahead).work, kAllWork);
}

}  // namespace
}  // namespace umbra::contract::pass
