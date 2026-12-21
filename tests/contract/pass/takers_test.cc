// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the devices that take a product's passes, and the times they
// show each other (include/umbra/contract/pass/takers.h). The takers are
// right when these hold:
//
// - Each device sees the summed rate and the fastest time of the others,
//   never its own.
// - A device that has no time, that left, or that stepped aside, counts in
//   neither. So the limit of a slower device goes when the faster ones go.
// - The last device that takes never steps aside.
// - A device shows how long it still renders its batch, until it is back.
//
// The tests give the times. The one test of a batch in flight reads the
// clock, with margins of minutes.

#include "umbra/contract/pass/takers.h"

#include <gtest/gtest.h>

#include <chrono>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/batch_size.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::PassCount;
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

// A CPU of 10 ms per pass beside GPUs of 1 and 2 ms. The GPUs render 1.5
// passes a millisecond together: one pass in 2/3 ms. Each device sees the
// others only.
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

// The limit goes when the faster device leaves. A CPU of 10 ms per pass,
// beside a GPU of 1 ms, takes none of 10 passes. Once the GPU leaves, the
// CPU is alone, and takes them.
TEST(TakersTest, TheLimitGoesWhenTheOthersLeave) {
  Takers takers;
  BatchSize size;
  size.Rendered(PassCount(1), milliseconds(10));
  const Taker cpu(takers, size.PassTime());
  const auto shared = [&] {
    return SharedPasses{.left = PassCount(10),
                        .devices = takers.count(),
                        .others = cpu.Others()};
  };
  {
    const Taker gpu(takers, milliseconds(1));
    EXPECT_EQ(size.Next(shared()), PassCount(0));
  }
  EXPECT_EQ(takers.count(), DeviceCount(1));
  EXPECT_EQ(size.Next(shared()), PassCount(10));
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

// A device shows how long it still renders its batch. A GPU renders 100
// passes of 1 s from now. So before 10 s, the others have not ended its
// batch, and a device ends its own in time. Once the GPU is back, its batch
// has ended.
TEST(TakersTest, ADeviceShowsTheBatchItRenders) {
  Takers takers;
  const Taker cpu(takers, std::chrono::seconds(10));
  Taker gpu(takers, std::chrono::seconds(1));
  gpu.Renders(std::chrono::steady_clock::now(), PassCount(100),
              std::chrono::seconds(1));
  EXPECT_FALSE(
      cpu.Others().CanFinishBefore(PassCount(), std::chrono::seconds(10)));
  gpu.Publish(std::chrono::seconds(1));
  EXPECT_TRUE(
      cpu.Others().CanFinishBefore(PassCount(), std::chrono::seconds(10)));
}

}  // namespace
}  // namespace umbra::contract::pass
