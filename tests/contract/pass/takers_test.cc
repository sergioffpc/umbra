// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the devices that take a product's zones see each other
// (include/umbra/contract/pass/takers.h). A device takes its share by rate
// only if it sees how many other devices take, and how fast they are. So these
// have to hold:
//
// - Each device sees the others' count and their rates added up, never its
//   own.
// - A device that shows no time counts among the others, and adds no rate. A
//   device that left counts no more.
// - A device shows the time of its newest steps.
// - A seat that a device frees serves the next device.
// - A device past the last seat counts, and shows no time.
// - A device sees company to come until every device the takers expect has
//   joined.
// - Devices that join, show their times and leave at once, from many threads,
//   leave no device counted and every seat free: a device that joins after
//   them sees no other.
//
// The tests make the times up, and read no clock.

#include "umbra/contract/pass/takers.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/share_by_rate.h"
#include "umbra/contract/pass/zone_size.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::ImageTileCount;
using base::quantity::ImageTilePassTotal;
using base::quantity::PixelCount;
using base::quantity::SampleTotal;
using std::chrono::milliseconds;

// Each device sees the others only. A device of 10 ms per pass of an image
// tile is beside two of 1 and 2 ms. Those two render 1000 and 500 passes of
// image tiles per second, 1500 together. The device of 1 ms sees the other
// two: 100 and 500, so 600 together.
TEST(TakersTest, EachDeviceSeesTheOthersCountAndRates) {
  Takers takers;
  const Taker slow(takers, milliseconds(10));
  const Taker fast(takers, milliseconds(1));
  const Taker middle(takers, milliseconds(2));
  EXPECT_EQ(slow.Others().count, TakerCount(2));
  EXPECT_EQ(slow.Others().rated, TakerCount(2));
  EXPECT_NEAR(slow.Others().rate_together.Value(), 1500.0, 1e-6);
  EXPECT_EQ(fast.Others().count, TakerCount(2));
  EXPECT_NEAR(fast.Others().rate_together.Value(), 600.0, 1e-6);
  EXPECT_EQ(middle.Others().count, TakerCount(2));
}

// A device alone sees no other. A device with no time yet counts among the
// devices that take, but shows no time, and adds no rate.
TEST(TakersTest, ADeviceWithNoTimeCountsAndShowsNone) {
  Takers takers;
  const Taker timed(takers, milliseconds(10));
  EXPECT_EQ(timed.Others().count, TakerCount(0));
  EXPECT_EQ(timed.Others().rated, TakerCount(0));
  const Taker untimed(takers, std::nullopt);
  EXPECT_EQ(timed.Others().count, TakerCount(1));
  EXPECT_EQ(timed.Others().rated, TakerCount(0));
  EXPECT_EQ(timed.Others().rate_together, WorkRate());
  EXPECT_EQ(untimed.Others().count, TakerCount(1));
  EXPECT_EQ(untimed.Others().rated, TakerCount(1));
}

// A device shows the time of its newest steps: 4 ms per pass of an image tile
// are 250 passes of image tiles per second. A device that shows none again is
// counted without a rate.
TEST(TakersTest, ADeviceShowsItsNewestTime) {
  Takers takers;
  const Taker one(takers, milliseconds(10));
  Taker other(takers, std::nullopt);
  other.Publish(milliseconds(4));
  EXPECT_EQ(one.Others().rated, TakerCount(1));
  EXPECT_NEAR(one.Others().rate_together.Value(), 250.0, 1e-9);
  other.Publish(std::nullopt);
  EXPECT_EQ(one.Others().count, TakerCount(1));
  EXPECT_EQ(one.Others().rated, TakerCount(0));
}

// A device takes all the work once the other has left. A device of 10 ms per
// pass of an image tile, beside one of 1 ms, takes its share of 1100 passes of
// image tiles: 1 part in 11 is 100, and half of it is 50. Once the other
// leaves, the device is alone, and takes all.
TEST(TakersTest, ADeviceIsAloneOnceTheOthersLeave) {
  Takers takers;
  ZoneSize size(ImageTileCount(1), PixelCount(256));
  size.Rendered(SampleTotal(256), milliseconds(10));
  const Taker slow(takers, size.ImageTilePassTime());
  const auto shared = [&] {
    return SharedWork{.left = ImageTilePassTotal(1100),
                      .others = slow.Others(),
                      .company = slow.company()};
  };
  {
    const Taker fast(takers, milliseconds(1));
    EXPECT_EQ(size.Next(shared()).work, ImageTilePassTotal(50));
  }
  EXPECT_EQ(slow.Others().count, TakerCount(0));
  EXPECT_EQ(size.Next(shared()).work, kAllWork);
}

// A seat that a device frees serves the next device.
TEST(TakersTest, ASeatFreedServesTheNextDevice) {
  Takers takers;
  const Taker one(takers, milliseconds(1));
  {
    const Taker left(takers, milliseconds(10));
  }
  EXPECT_EQ(one.Others().count, TakerCount(0));
  EXPECT_EQ(one.Others().rated, TakerCount(0));
  const Taker next(takers, milliseconds(5));
  EXPECT_EQ(one.Others().rated, TakerCount(1));
  EXPECT_NEAR(one.Others().rate_together.Value(), 200.0, 1e-9);
}

// A device past the last seat takes zones like any other, and counts among
// the devices that take. Its time stays unseen, so the others see one device
// without a rate.
TEST(TakersTest, ADevicePastTheLastSeatCountsAndShowsNoTime) {
  Takers takers;
  std::vector<std::unique_ptr<Taker>> seated;
  for (std::uint32_t device = 0; device < kMostTimedTakers.Value(); ++device) {
    seated.push_back(std::make_unique<Taker>(takers, milliseconds(1)));
  }
  const Taker past(takers, milliseconds(1));
  EXPECT_EQ(past.Others().count, TakerCount(kMostTimedTakers.Value()));
  const OtherTakers seen = seated.front()->Others();
  EXPECT_EQ(seen.count, TakerCount(kMostTimedTakers.Value()));
  EXPECT_EQ(seen.rated, TakerCount(kMostTimedTakers.Value() - 1));
  EXPECT_EQ(past.Others().rated, TakerCount(kMostTimedTakers.Value()));
}

// A device sees company to come until every device the takers expect has
// joined. A device that left does not come back as company to come.
TEST(TakersTest, ADeviceAloneSeesTheDevicesToCome) {
  Takers takers;
  takers.Expect(DeviceCount(2));
  const Taker first(takers, milliseconds(10));
  EXPECT_EQ(first.company(), Company::kToCome);
  {
    const Taker second(takers, milliseconds(1));
    EXPECT_EQ(first.company(), Company::kHere);
  }
  EXPECT_EQ(first.company(), Company::kHere);
}

// Takers that expect nothing see no company to come.
TEST(TakersTest, TakersThatExpectNothingSeeNoneToCome) {
  Takers takers;
  const Taker device(takers, milliseconds(10));
  EXPECT_EQ(device.company(), Company::kHere);
}

// Devices join, show their times, read the others and leave, all at once,
// each on its own thread. No lock orders them, so what a device reads
// meanwhile is one zone's guess: a count of seats, and a sum of rates that is
// a number and not negative. Once all have left, a new device sees no other.
TEST(TakersTest, DevicesJoinShowAndLeaveAtOnce) {
  constexpr std::uint32_t kDevices = 8;
  constexpr std::uint32_t kRounds = 2000;
  Takers takers;
  takers.Expect(DeviceCount(kDevices));
  {
    std::vector<std::jthread> devices;
    for (std::uint32_t device = 0; device < kDevices; ++device) {
      devices.emplace_back([&takers, device] {
        for (std::uint32_t round = 0; round < kRounds; ++round) {
          Taker taker(takers, std::nullopt);
          taker.Publish(milliseconds(1 + device));
          const OtherTakers others = taker.Others();
          EXPECT_LE(others.rated.Value(), kMostTimedTakers.Value());
          EXPECT_GE(others.rate_together, WorkRate());
        }
      });
    }
  }
  const Taker after(takers, milliseconds(1));
  EXPECT_EQ(after.Others().count, TakerCount(0));
  EXPECT_EQ(after.Others().rated, TakerCount(0));
  EXPECT_EQ(after.company(), Company::kHere);
}

}  // namespace
}  // namespace umbra::contract::pass
