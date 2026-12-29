// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how large a zone a device takes from the work at hand
// (include/umbra/contract/pass/zone_size.h). The tests count work in passes of
// image tiles, and time it per pass of an image tile. They check that:
//
// - a device that has measured nothing takes its first zone by image tiles;
// - a device alone takes all it is given;
// - beside other devices, a device takes at most its share of the work at
//   hand: one part in 2D until every device shows a time, then by the rates;
// - a slower device takes only what it finishes before the others finish the
//   rest, and none at all when it would end last;
// - the time per pass of an image tile is a moving average of what the device
//   measured, and lasts from product to product.

#include "umbra/contract/pass/zone_size.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/other_devices.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::ImageTileCount;
using base::quantity::ImageTilePassTotal;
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

// The work of `left` passes of image tiles shared with `others`, which hold
// `devices` devices with this one.
SharedWork Shared(std::uint64_t left, std::uint32_t devices,
                  const OtherDevices& others = {}) {
  return {.left = ImageTilePassTotal(left),
          .devices = DeviceCount(devices),
          .others = others};
}

// The other devices, one of each time per pass of an image tile, none busy.
OtherDevices Others(
    std::initializer_list<std::chrono::duration<double>> times) {
  OtherDevices others;
  for (const std::chrono::duration<double> time : times) {
    others.Add(time);
  }
  return others;
}

// A device that has measured nothing takes one image tile for each of its
// threads, and no limit of work.
TEST(ZoneSizeTest, TheFirstZoneIsAnImageTileForEachThread) {
  const ZoneLimit limit = EightThreads().Next(Shared(1000, 1));
  EXPECT_EQ(limit.image_tiles, ImageTileCount(8));
  EXPECT_EQ(limit.work, kAllWork);
}

// A device alone takes all the work at hand: no other device waits for it.
TEST(ZoneSizeTest, ADeviceAloneTakesAllItIsGiven) {
  const ZoneLimit limit = Timed(milliseconds(1)).Next(Shared(1000, 1));
  EXPECT_EQ(limit.image_tiles, kAllImageTiles);
  EXPECT_EQ(limit.work, kAllWork);
}

// While other devices show no time, a device takes one part in 2D of the work
// at hand, rounded up. Of 1000 passes of image tiles and 2 devices, that is
// 250.
TEST(ZoneSizeTest, TakesOnePartInTwoDBeforeTheOthersShowATime) {
  const ZoneLimit limit = Timed(milliseconds(1)).Next(Shared(1000, 2));
  EXPECT_EQ(limit.work, ImageTilePassTotal(250));
}

// Once every device shows a time, a device takes its share by the rates. A
// device of 1 ms per pass of an image tile beside one of 3 ms renders 3 of
// every 4: 750 of 1000. The other renders 1 of every 4, 250, which it also
// finishes in time.
TEST(ZoneSizeTest, TakesItsShareByTheRates) {
  EXPECT_EQ(Timed(milliseconds(1))
                .Next(Shared(1000, 2, Others({milliseconds(3)})))
                .work,
            ImageTilePassTotal(750));
  EXPECT_EQ(Timed(milliseconds(3))
                .Next(Shared(1000, 2, Others({milliseconds(1)})))
                .work,
            ImageTilePassTotal(250));
}

// A slower device takes only the work that it finishes no later than the
// others finish the rest. At 3 ms beside 1 ms, of 5 passes of image tiles:
// 1 ends at 3 ms, and the other renders the other 4 by 4 ms; 2 would end at
// 6 ms, after the other's 3 at 3 ms. Of 2, it takes none, and leaves them to
// the faster device. The faster device has no such limit.
TEST(ZoneSizeTest, ASlowerDeviceLeavesTheLastWorkToTheFasterOnes) {
  const ZoneSize slow = Timed(milliseconds(3));
  EXPECT_EQ(slow.Next(Shared(5, 2, Others({milliseconds(1)}))).work,
            ImageTilePassTotal(1));
  EXPECT_EQ(slow.Next(Shared(2, 2, Others({milliseconds(1)}))).work,
            ImageTilePassTotal(0));
  EXPECT_EQ(
      Timed(milliseconds(1)).Next(Shared(2, 2, Others({milliseconds(3)}))).work,
      ImageTilePassTotal(2));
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
// its first zone by image tiles: it cannot tell how fast they will be.
TEST(ZoneSizeTest, ADeviceAheadOfTheOthersTakesItsFirstZoneByImageTiles) {
  ZoneSize size = Timed(milliseconds(1));
  size.Begin();
  const ZoneLimit limit =
      size.Next(Shared(1000, 1, OtherDevices(Company::kToCome)));
  EXPECT_EQ(limit.image_tiles, ImageTileCount(8));
  EXPECT_EQ(limit.work, kAllWork);
  size.Rendered(SampleTotal(256), milliseconds(1));
  EXPECT_EQ(size.Next(Shared(1000, 1, OtherDevices(Company::kToCome))).work,
            kAllWork);
}

}  // namespace
}  // namespace umbra::contract::pass
