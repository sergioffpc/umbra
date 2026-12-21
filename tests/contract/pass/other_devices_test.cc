// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a device reads of the other devices' times
// (include/umbra/contract/pass/other_devices.h). The figures are right when
// these hold:
//
// - The fastest time and the time for a pass together come of the times
//   added, and are zero with none.
// - The others finish whole passes: k passes take at least one pass of the
//   fastest, and as long as the k-th end among all their passes.
// - A pass that ends with the time ends in time.
// - A batch a device renders delays its passes. A batch that ends after the
//   time keeps the others from finishing before it.
// - Times of zero or less, and devices past the most seats, count in none.

#include "umbra/contract/pass/other_devices.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::DeviceCount;
using base::quantity::PassCount;
using std::chrono::milliseconds;

// The time in milliseconds.
double Millis(std::chrono::duration<double> time) {
  return std::chrono::duration<double, std::milli>(time).count();
}

// GPUs of 1 and 2 ms per pass render 1.5 passes a millisecond together: one
// pass in 2/3 ms. The fastest renders a pass in 1 ms.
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

// Two GPUs of 1 ms render 2 passes a millisecond together. A rate would see
// 3 passes done at 1.5 ms. But each GPU renders whole passes: they end at 1
// and 2 ms. So the third pass ends at 2 ms. Before 1.9 ms, the GPUs finish
// 2 passes, not 3.
TEST(OtherDevicesTest, TheOthersFinishWholePasses) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(1));
  const std::chrono::duration<double> before(0.0019);
  EXPECT_TRUE(others.CanFinishBefore(PassCount(2), before));
  EXPECT_FALSE(others.CanFinishBefore(PassCount(3), before));
  EXPECT_TRUE(others.CanFinishBefore(PassCount(3), milliseconds(3)));
}

// The k-th end among the passes of all the others. GPUs of 1 and 3 ms end
// passes at 1, 2, 3, 3, 4 ms... The fourth ends at 3 ms, the fifth at 4 ms.
TEST(OtherDevicesTest, KPassesTakeTheKthEnd) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(3));
  const std::chrono::duration<double> just_after(0.00301);
  EXPECT_TRUE(others.CanFinishBefore(PassCount(4), just_after));
  EXPECT_FALSE(others.CanFinishBefore(PassCount(5), just_after));
}

// A pass that ends just as the time does ends in time, not before it. A GPU
// of 1 ms finishes 2 passes before 3 ms, not 3.
TEST(OtherDevicesTest, APassThatEndsWithTheTimeIsNotBefore) {
  OtherDevices others;
  others.Add(milliseconds(1));
  EXPECT_TRUE(others.CanFinishBefore(PassCount(2), milliseconds(3)));
  EXPECT_FALSE(others.CanFinishBefore(PassCount(3), milliseconds(3)));
}

// A batch in flight delays the passes after it. A GPU of 1 ms that ends
// its batch in 2 ms ends its next passes at 3, 4 ms... Before 3.5 ms it
// finishes one, not two.
TEST(OtherDevicesTest, ABatchInFlightDelaysThePasses) {
  OtherDevices others;
  others.Add(milliseconds(1), milliseconds(2));
  const std::chrono::duration<double> before(0.0035);
  EXPECT_TRUE(others.CanFinishBefore(PassCount(1), before));
  EXPECT_FALSE(others.CanFinishBefore(PassCount(2), before));
}

// A batch that ends after the time keeps the product open past it. A GPU
// that ends its batch in 5 ms has not finished before 4 ms, even with no
// pass left to it. Nor have the others, whatever the rest finish.
TEST(OtherDevicesTest, ABatchThatEndsAfterTheTimeIsNotFinished) {
  OtherDevices others;
  others.Add(milliseconds(1));
  others.Add(milliseconds(1), milliseconds(5));
  EXPECT_FALSE(others.CanFinishBefore(PassCount(), milliseconds(4)));
  EXPECT_TRUE(others.CanFinishBefore(PassCount(), milliseconds(6)));
}

// No other device with a time finishes no pass. Nor does a device of no
// time count. Of no passes, the others are done at once.
TEST(OtherDevicesTest, NoOtherDeviceFinishesNoPass) {
  OtherDevices others;
  others.Add(milliseconds(0));
  EXPECT_EQ(others.timed(), DeviceCount());
  EXPECT_FALSE(others.CanFinishBefore(PassCount(1), std::chrono::seconds(1)));
  EXPECT_TRUE(others.CanFinishBefore(PassCount(), milliseconds(0)));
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
