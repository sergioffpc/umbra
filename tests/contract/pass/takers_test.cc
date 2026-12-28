// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how the devices that take a product's passes see each other
// (include/umbra/contract/pass/takers.h). A slow device leaves the last passes
// only if it sees the faster ones, and somebody must always render them. So
// these have to hold:
//
// - Each device sees the others' speed together and the fastest time among
//   them, never its own.
// - A device that shows no time, that left, or that stepped aside, counts in
//   neither. So a slower device takes passes again when the faster ones go.
// - The last device that takes never steps aside.
// - While a device renders a batch, the others see when the batch should end.
//
// The tests make the times up. One test reads the clock, that of a batch being
// rendered. Its times are more than a minute apart, so a slow machine does not
// change its result.

#include "umbra/contract/pass/takers.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/zone_size.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::ImageTileCount;
using base::quantity::ImageTilePassTotal;
using base::quantity::PixelCount;
using base::quantity::SampleTotal;
using std::chrono::milliseconds;

// The other devices' figures, in milliseconds.
struct Seen {
  // The time the others take for one pass between them.
  double together = 0.0;
  // The fastest other device's time per pass.
  double fastest = 0.0;
};

// What `taker` sees of the other devices.
Seen SeenBy(const Taker& taker) {
  const OtherDevices others = taker.Others();
  return {
      .together =
          std::chrono::duration<double, std::milli>(others.PassTimeTogether())
              .count(),
      .fastest =
          std::chrono::duration<double, std::milli>(others.Fastest()).count(),
  };
}

// Each device sees the others only. A CPU of 10 ms per pass is beside GPUs of 1
// and 2 ms. The GPUs render 1.5 passes per millisecond together, one pass every
// 2/3 ms.
TEST(TakersTest, EachDeviceSeesTheOthersTimes) {
  Takers takers;
  const Taker cpu(takers, milliseconds(10));
  const Taker gpu0(takers, milliseconds(1));
  const Taker gpu1(takers, milliseconds(2));
  EXPECT_EQ(takers.count(), DeviceCount(3));
  EXPECT_NEAR(SeenBy(cpu).together, 2.0 / 3.0, 1e-9);
  EXPECT_DOUBLE_EQ(SeenBy(cpu).fastest, 1.0);
  EXPECT_NEAR(SeenBy(gpu0).together, 10.0 / 6.0, 1e-9);
  EXPECT_DOUBLE_EQ(SeenBy(gpu0).fastest, 2.0);
}

// A device alone sees no other. A device with no time yet counts among the
// devices that take, but shows no time.
TEST(TakersTest, ADeviceWithNoTimeShowsNone) {
  Takers takers;
  const Taker cpu(takers, milliseconds(10));
  EXPECT_DOUBLE_EQ(SeenBy(cpu).fastest, 0.0);
  const Taker untimed(takers, std::nullopt);
  EXPECT_EQ(takers.count(), DeviceCount(2));
  EXPECT_DOUBLE_EQ(SeenBy(cpu).fastest, 0.0);
}

// A device shows the time of its newest batch.
TEST(TakersTest, ADeviceShowsItsNewestTime) {
  Takers takers;
  const Taker cpu(takers, milliseconds(10));
  Taker gpu(takers, std::nullopt);
  gpu.Publish(milliseconds(4));
  EXPECT_DOUBLE_EQ(SeenBy(cpu).fastest, 4.0);
}

// A slower device takes the last work once the faster one has left. A CPU of
// 10 ms per pass of an image tile, beside a GPU of 1 ms, takes none of 10
// passes of image tiles. Once the GPU leaves, the CPU is alone, and takes them.
TEST(TakersTest, TheLimitGoesWhenTheOthersLeave) {
  Takers takers;
  ZoneSize size(ImageTileCount(1), PixelCount(256));
  size.Rendered(SampleTotal(256), milliseconds(10));
  const Taker cpu(takers, size.ImageTilePassTime());
  const auto shared = [&] {
    return SharedWork{.left = ImageTilePassTotal(10),
                      .devices = takers.count(),
                      .others = cpu.Others()};
  };
  {
    const Taker gpu(takers, milliseconds(1));
    EXPECT_EQ(size.Next(shared()).work, ImageTilePassTotal(0));
  }
  EXPECT_EQ(takers.count(), DeviceCount(1));
  EXPECT_EQ(size.Next(shared()).work, kAllWork);
}

// A device that steps aside counts no more, and shows no time. The last
// device that takes stays. It steps back in with its time.
TEST(TakersTest, TheLastDeviceNeverStepsAside) {
  Takers takers;
  Taker cpu(takers, milliseconds(10));
  Taker gpu(takers, milliseconds(1));
  EXPECT_EQ(cpu.StepAside(), Aside::kSteppedAside);
  EXPECT_EQ(takers.count(), DeviceCount(1));
  EXPECT_DOUBLE_EQ(SeenBy(gpu).fastest, 0.0);
  EXPECT_EQ(gpu.StepAside(), Aside::kLast);
  EXPECT_EQ(takers.count(), DeviceCount(1));

  cpu.StepBack(milliseconds(10));
  EXPECT_EQ(takers.count(), DeviceCount(2));
  EXPECT_DOUBLE_EQ(SeenBy(gpu).fastest, 10.0);
}

// A device that leaves after it stepped aside leaves the count as it is. A
// seat it frees serves the next device.
TEST(TakersTest, ADeviceAsideLeavesTheCountAsItIs) {
  Takers takers;
  const Taker gpu(takers, milliseconds(1));
  {
    Taker cpu(takers, milliseconds(10));
    EXPECT_EQ(cpu.StepAside(), Aside::kSteppedAside);
  }
  EXPECT_EQ(takers.count(), DeviceCount(1));
  const Taker other(takers, milliseconds(5));
  EXPECT_DOUBLE_EQ(SeenBy(gpu).fastest, 5.0);
}

// A device sees company to come until every device the takers expect has
// joined. A device that left does not come back as company to come.
TEST(TakersTest, ADeviceAloneSeesTheDevicesToCome) {
  Takers takers;
  takers.Expect(DeviceCount(2));
  const Taker cpu(takers, milliseconds(10));
  EXPECT_EQ(cpu.Others().company(), Company::kToCome);
  {
    const Taker gpu(takers, milliseconds(1));
    EXPECT_EQ(cpu.Others().company(), Company::kHere);
  }
  EXPECT_EQ(cpu.Others().company(), Company::kHere);
}

// Takers that expect nothing see no company to come.
TEST(TakersTest, TakersThatExpectNothingSeeNoneToCome) {
  Takers takers;
  const Taker cpu(takers, milliseconds(10));
  EXPECT_EQ(cpu.Others().company(), Company::kHere);
}

// A device shows how long it still renders its zones. A GPU renders for
// 100 s more. So the others see that it is not done before 10 s. Once the GPU
// is back from its zones, they see it free.
TEST(TakersTest, ADeviceShowsTheZonesItRenders) {
  Takers takers;
  const Taker cpu(takers, std::chrono::seconds(10));
  Taker gpu(takers, std::chrono::seconds(1));
  gpu.RendersUntil(std::chrono::steady_clock::now() +
                   std::chrono::seconds(100));
  EXPECT_FALSE(cpu.Others().CanFinishBefore(ImageTilePassTotal(),
                                            std::chrono::seconds(10)));
  gpu.Publish(std::chrono::seconds(1));
  EXPECT_TRUE(cpu.Others().CanFinishBefore(ImageTilePassTotal(),
                                           std::chrono::seconds(10)));
}

}  // namespace
}  // namespace umbra::contract::pass
