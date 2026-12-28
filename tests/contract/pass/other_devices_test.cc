// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a device computes from the other devices' times
// (include/umbra/contract/pass/other_devices.h). A device sizes its last
// batches by these numbers. A wrong one makes the device take a batch that ends
// after all others, or leave passes that it should take. The numbers are right
// when these hold:
//
// - The fastest time, and the time per pass of the others together, follow from
//   the times added. Both are zero with none.
// - The others finish whole passes. List the ends of all their passes in order:
//   the others have finished k passes at the k-th end.
// - A pass that ends at the time itself is not finished before it.
// - A batch that a device renders delays its passes. A batch that ends after
//   the time keeps the others from being finished before it.
// - Times of zero or less, and devices past the most seats, count in none.

#include "umbra/contract/pass/other_devices.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::ImageTilePassTotal;
using std::chrono::milliseconds;

// The time in milliseconds.
double Millis(std::chrono::duration<double> time) {
  return std::chrono::duration<double, std::milli>(time).count();
}

// GPUs of 1 and 2 ms per pass render 1.5 passes per millisecond together, which
// is one pass every 2/3 ms. The fastest renders a pass in 1 ms.
TEST(OtherDevicesTest, TheFiguresComeOfTheTimes) {
  OtherDevices others;
  EXPECT_EQ(others.timed(), DeviceCount());
  EXPECT_DOUBLE_EQ(Millis(others.Fastest()), 0.0);
  EXPECT_DOUBLE_EQ(Millis(others.PassTimeTogether()), 0.0);
  others.Add(milliseconds(2));
  others.Add(milliseconds(1));
  EXPECT_EQ(others.timed(), DeviceCount(2));
  EXPECT_DOUBLE_EQ(Millis(others.Fastest()), 1.0);
  EXPECT_NEAR(Millis(others.PassTimeTogether()), 2.0 / 3.0, 1e-9);
}

// Two GPUs of 1 ms render 2 passes per millisecond together. At that rate, 3
// passes would be done at 1.5 ms. But each GPU renders whole passes, which end
// at 1 and 2 ms, so the third pass ends at 2 ms. Before 1.9 ms, the GPUs finish
// 2 passes, not 3.
TEST(OtherDevicesTest, TheOthersFinishWholePasses) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(1));
  const std::chrono::duration<double> before(0.0019);
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(2), before));
  EXPECT_FALSE(others.CanFinishBefore(ImageTilePassTotal(3), before));
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(3), milliseconds(3)));
}

// The others have finished k passes at the k-th end among all their passes.
// GPUs of 1 and 3 ms end passes at 1, 2, 3, 3, 4 ms and so on. The fourth ends
// at 3 ms, and the fifth at 4 ms.
TEST(OtherDevicesTest, KPassesTakeTheKthEnd) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(3));
  const std::chrono::duration<double> just_after(0.00301);
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(4), just_after));
  EXPECT_FALSE(others.CanFinishBefore(ImageTilePassTotal(5), just_after));
}

// A pass that ends at the time itself is not finished before it. A GPU of 1 ms
// finishes 2 passes before 3 ms, not 3.
TEST(OtherDevicesTest, APassThatEndsWithTheTimeIsNotBefore) {
  OtherDevices others;
  others.Add(milliseconds(1));
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(2), milliseconds(3)));
  EXPECT_FALSE(others.CanFinishBefore(ImageTilePassTotal(3), milliseconds(3)));
}

// A batch that a device renders delays the passes after it. A GPU of 1 ms that
// ends its batch in 2 ms ends its next passes at 3 ms, 4 ms and so on. Before
// 3.5 ms it finishes one, not two.
TEST(OtherDevicesTest, ABatchInFlightDelaysThePasses) {
  OtherDevices others;
  others.Add(milliseconds(1), milliseconds(2));
  const std::chrono::duration<double> before(0.0035);
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(1), before));
  EXPECT_FALSE(others.CanFinishBefore(ImageTilePassTotal(2), before));
}

// A batch that ends after the time keeps the product open past it. A GPU
// that ends its batch in 5 ms has not finished before 4 ms, even with no
// pass left to it. Nor have the others, whatever the rest finish.
TEST(OtherDevicesTest, ABatchThatEndsAfterTheTimeIsNotFinished) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(1), milliseconds(5));
  EXPECT_FALSE(others.CanFinishBefore(ImageTilePassTotal(), milliseconds(4)));
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(), milliseconds(6)));
}

// When no other device shows a time, the others finish no pass, however long
// they have. A device added with a time of zero shows none. No passes at all
// are finished at once.
TEST(OtherDevicesTest, NoOtherDeviceFinishesNoPass) {
  OtherDevices others;
  others.Add(milliseconds(0));
  EXPECT_EQ(others.timed(), DeviceCount());
  EXPECT_FALSE(
      others.CanFinishBefore(ImageTilePassTotal(1), std::chrono::seconds(1)));
  EXPECT_TRUE(others.CanFinishBefore(ImageTilePassTotal(), milliseconds(0)));
}

// The others count up to kMostTimedTakers devices, and no more.
TEST(OtherDevicesTest, CountsUpToTheMostSeats) {
  OtherDevices others;
  for (std::uint32_t device = 0; device <= kMostTimedTakers.Value(); ++device) {
    others.Add(milliseconds(1));
  }
  EXPECT_EQ(others.timed(), kMostTimedTakers);
}

// The company is what the others were made with.
TEST(OtherDevicesTest, KeepsTheCompany) {
  EXPECT_EQ(OtherDevices().company(), Company::kHere);
  EXPECT_EQ(OtherDevices(Company::kToCome).company(), Company::kToCome);
}

}  // namespace
}  // namespace umbra::contract::pass
