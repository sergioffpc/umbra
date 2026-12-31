// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the board of the render devices' live figures
// (include/umbra/base/machine/live_devices.h): a post puts a render node's
// devices on it, keeps each device's wait of the post before, and replaces what
// the render node posted then; forgetting takes the render node off. The board
// is the process's, so each test uses render node ids of its own and
// forgets them at the end.

#include "umbra/base/machine/live_devices.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"

namespace umbra::base::machine {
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
                      .slowdown = std::nullopt,
                      .busy = std::nullopt,
                      .throttled = std::nullopt,
                      .others = std::nullopt}};
}

// The render node of id `id`.
identity::RenderNodeId RenderNode(std::uint32_t id) {
  return identity::RenderNodeId{id};
}

// The devices of render node `render_node` on the board.
std::vector<LiveDevice> DevicesOf(identity::RenderNodeId render_node) {
  std::vector<LiveDevice> devices;
  for (const LiveDevice& device : ReadLiveDevices()) {
    if (device.render_node == render_node) {
      devices.push_back(device);
    }
  }
  return devices;
}

// A second post replaces a device's figures, and keeps its earlier wait as
// `before`, from which the share is measured. A device that the first post did
// not have has no `before`.
TEST(LiveDevicesTest, ASecondPostKeepsTheWaitOfTheFirst) {
  const Clock::time_point first = Clock::time_point(std::chrono::hours(1));
  const Clock::time_point second = first + std::chrono::seconds(1);
  const std::vector<NamedFigures> before = {Cpu("cpu0", nanoseconds(10))};
  const std::vector<NamedFigures> after = {Cpu("cpu0", nanoseconds(30)),
                                           Cpu("cpu1", nanoseconds(5))};
  PostLiveDevices(RenderNode(901), base::identity::HostName("render-01"),
                  before, first);
  PostLiveDevices(RenderNode(901), base::identity::HostName("render-01"), after,
                  second);

  const std::vector<LiveDevice> devices = DevicesOf(RenderNode(901));
  ASSERT_EQ(devices.size(), 2U);
  EXPECT_EQ(devices.at(0).node, base::identity::HostName("render-01"));
  EXPECT_EQ(devices.at(0).named.figures.waited, nanoseconds(30));
  EXPECT_EQ(devices.at(0).heard, second);
  ASSERT_TRUE(devices.at(0).before.has_value());
  EXPECT_EQ(devices.at(0).before->waited, nanoseconds(10));
  EXPECT_EQ(devices.at(0).before->heard, first);
  EXPECT_FALSE(devices.at(1).before.has_value());
  ForgetLiveDevices(RenderNode(901));
}

// Forgetting a render node takes off its devices alone. The case posts two
// render nodes and forgets one.
TEST(LiveDevicesTest, ForgettingARenderNodeLeavesTheOthers) {
  const std::vector<NamedFigures> devices = {Cpu("cpu0", nanoseconds(0))};
  PostLiveDevices(RenderNode(902), base::identity::HostName("render-02"),
                  devices, Clock::now());
  PostLiveDevices(RenderNode(903), base::identity::HostName("render-03"),
                  devices, Clock::now());
  ForgetLiveDevices(RenderNode(902));

  EXPECT_TRUE(DevicesOf(RenderNode(902)).empty());
  EXPECT_EQ(DevicesOf(RenderNode(903)).size(), 1U);
  ForgetLiveDevices(RenderNode(903));
}

// A wait that began 3 s before the first heartbeat, and has not ended,
// counts as it goes: each heartbeat's total grows by the time between them.
// So the share between two heartbeats is the whole of it.
TEST(WaitClockTest, CountsTheWaitInProgress) {
  const Clock::time_point start = Clock::time_point(std::chrono::hours(1));
  WaitClock clock;
  clock.Add(std::chrono::seconds(2));
  clock.Began(start);

  EXPECT_EQ(clock.Total(start + std::chrono::seconds(3)),
            std::chrono::seconds(5));
  EXPECT_EQ(clock.Total(start + std::chrono::seconds(4)),
            std::chrono::seconds(6));
  // A wait that ended adds its time, and counts no more as it goes.
  clock.Ended(std::chrono::seconds(5));
  EXPECT_EQ(clock.Total(start + std::chrono::seconds(9)),
            std::chrono::seconds(7));
}

// The board's two heartbeats of a device in a wait begun 3 s before give a
// share of the time between them of 100%.
TEST(WaitClockTest, ADeviceStarvedAcrossHeartbeatsWaitedAllOfTheLastOne) {
  const Clock::time_point start = Clock::time_point(std::chrono::hours(2));
  WaitClock clock;
  clock.Began(start);
  for (const int second : {3, 4, 5}) {
    const Clock::time_point heard = start + std::chrono::seconds(second);
    const std::vector<NamedFigures> devices = {Cpu("cpu0", clock.Total(heard))};
    PostLiveDevices(RenderNode(904), base::identity::HostName("render-04"),
                    devices, heard);
    if (second == 3) {
      continue;
    }
    const LiveDevice device = DevicesOf(RenderNode(904)).at(0);
    ASSERT_TRUE(device.before.has_value());
    EXPECT_EQ(*device.named.figures.waited - *device.before->waited,
              device.heard - device.before->heard);
  }
  ForgetLiveDevices(RenderNode(904));
}

}  // namespace
}  // namespace umbra::base::machine
