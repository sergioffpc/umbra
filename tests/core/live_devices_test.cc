// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the board of the render devices' live figures
// (include/umbra/core/live_devices.h): a post puts a render node's devices
// on it, keeps each device's wait of the post before, and replaces what the
// render node posted then; forgetting takes the render node off. The board
// is the process's, so each test uses render node numbers of its own and
// forgets them at the end.

#include "umbra/core/live_devices.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace umbra::core {
namespace {

using std::chrono::nanoseconds;
using Clock = std::chrono::steady_clock;

// Device `device` of a CPU, having waited `waited`.
NamedFigures Cpu(const char* device, nanoseconds waited) {
  return {.device = device,
          .memory = DeviceMemory::kRam,
          .figures = {.waited = waited,
                      .memory_used = std::nullopt,
                      .memory_total = std::nullopt,
                      .slowdown = std::nullopt}};
}

// The devices of render node `number` on the board.
std::vector<LiveDevice> DevicesOf(std::uint32_t number) {
  std::vector<LiveDevice> devices;
  for (const LiveDevice& device : ReadLiveDevices()) {
    if (device.node_number == number) {
      devices.push_back(device);
    }
  }
  return devices;
}

TEST(LiveDevicesTest, ASecondPostKeepsTheWaitOfTheFirst) {
  const Clock::time_point first = Clock::time_point(std::chrono::hours(1));
  const Clock::time_point second = first + std::chrono::seconds(1);
  const std::vector<NamedFigures> before = {Cpu("cpu0", nanoseconds(10))};
  const std::vector<NamedFigures> after = {Cpu("cpu0", nanoseconds(30)),
                                           Cpu("cpu1", nanoseconds(5))};
  PostLiveDevices(901, "render-01", before, first);
  PostLiveDevices(901, "render-01", after, second);

  const std::vector<LiveDevice> devices = DevicesOf(901);
  ASSERT_EQ(devices.size(), 2U);
  EXPECT_EQ(devices.at(0).node, "render-01");
  EXPECT_EQ(devices.at(0).named.figures.waited, nanoseconds(30));
  EXPECT_EQ(devices.at(0).heard, second);
  ASSERT_TRUE(devices.at(0).before.has_value());
  EXPECT_EQ(devices.at(0).before->waited, nanoseconds(10));
  EXPECT_EQ(devices.at(0).before->heard, first);
  EXPECT_FALSE(devices.at(1).before.has_value());
  ForgetLiveDevices(901);
}

TEST(LiveDevicesTest, ForgettingARenderNodeLeavesTheOthers) {
  const std::vector<NamedFigures> devices = {Cpu("cpu0", nanoseconds(0))};
  PostLiveDevices(902, "render-02", devices, Clock::now());
  PostLiveDevices(903, "render-03", devices, Clock::now());
  ForgetLiveDevices(902);

  EXPECT_TRUE(DevicesOf(902).empty());
  EXPECT_EQ(DevicesOf(903).size(), 1U);
  ForgetLiveDevices(903);
}

}  // namespace
}  // namespace umbra::core
