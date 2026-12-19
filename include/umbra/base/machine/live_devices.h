// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What each render device says of itself while it renders, as the live
// progress shows it under a render phase
// (docs/adr/0074-the-progress-shows-the-machines-io.md). A device that
// waits for passes, or one whose clocks slow down from heat or a power cap,
// shows nothing else while the render runs.
//
// The figures, each absent when the device cannot read it:
//
// - The time the device waited for passes, summed over every product it
//   rendered, the wait in progress included. A render node's device waits
//   for the coordinator node's blocks.
//   The share of the last second it waited is the growth of this sum over
//   that second.
// - Its memory in use and its total: the NUMA node's RAM for a CPU device,
//   the VRAM for a GPU device.
// - Why its clocks are slowed down, if they are.
// - A GPU's load over the last second: the share of the time a kernel ran,
//   the share it ran slowed by its power or thermal limit, and the share
//   that other processes took. The machine's GPU line shows their means
//   over the machine's GPUs. The device lines leave them out: a GPU busy
//   near 100% is the design, and says nothing of one device.
//
// The board holds the figures last heard of every render node's devices.
// A render node posts its own at each heartbeat. The coordinator node posts
// each render node's as the heartbeat arrives, and forgets a render node that
// is gone. The app reads the board to draw the device lines. Core only holds
// the figures; the app presents them (docs/adr/0061-core-reports-
// diagnostics-the-app-presents-them.md).

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/network.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// Why a device's clocks are slowed down.
enum class Slowdown : std::uint8_t {
  // They are not.
  kNone,
  // The device is too hot.
  kThermal,
  // The device reached its power cap, or a power brake holds it.
  kPower,
};

// What a device's memory figures count.
enum class DeviceMemory : std::uint8_t {
  // The RAM of a CPU device's NUMA node.
  kRam,
  // A GPU's own memory.
  kVram,
};

// A device's figures at one instant.
struct LiveFigures {
  // The time the device waited for passes, since it was made.
  std::optional<std::chrono::nanoseconds> waited;
  // The memory in use, and the memory there is.
  std::optional<quantity::Bytes> memory_used;
  std::optional<quantity::Bytes> memory_total;
  // Why its clocks are slowed down, or kNone.
  std::optional<Slowdown> slowdown;
  // A GPU's shares of the last second: the time a kernel ran, the time it
  // ran slowed by its power or thermal limit, and the time other processes
  // than umbra took.
  std::optional<quantity::Fraction> busy;
  std::optional<quantity::Fraction> throttled;
  std::optional<quantity::Fraction> others;
};

// The time a device waited for passes, summed over every product it
// rendered, with the wait in progress counted as it goes. The device's
// thread says when a wait begins and when it ends. Any thread reads the
// total at any time: the calls are relaxed atomics. So a device starved for
// seconds shows its total growing at each read, not one jump at the end.
class WaitClock {
 public:
  // Adds `wait`, a wait that began and ended.
  void Add(std::chrono::steady_clock::duration wait) {
    nanoseconds_.fetch_add(
        std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count(),
        std::memory_order_relaxed);
  }

  // Says that a wait began at `start`.
  void Began(std::chrono::steady_clock::time_point start) {
    began_.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                     start.time_since_epoch())
                     .count(),
                 std::memory_order_relaxed);
  }

  // Says that the wait in progress ended, after `wait`, and adds it.
  void Ended(std::chrono::steady_clock::duration wait) {
    began_.store(kNoWait, std::memory_order_relaxed);
    Add(wait);
  }

  // The time waited up to `now`: the waits that ended, and the one in
  // progress since it began.
  [[nodiscard]] std::chrono::nanoseconds Total(
      std::chrono::steady_clock::time_point now) const {
    const std::chrono::nanoseconds ended(
        nanoseconds_.load(std::memory_order_relaxed));
    const std::int64_t began = began_.load(std::memory_order_relaxed);
    if (began == kNoWait) {
      return ended;
    }
    const std::chrono::nanoseconds going =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            now.time_since_epoch()) -
        std::chrono::nanoseconds(began);
    return ended + std::max(going, std::chrono::nanoseconds(0));
  }

 private:
  // `began_` while no wait is in progress.
  static constexpr std::int64_t kNoWait = -1;
  // The waits that ended, in nanoseconds.
  // NOLINTNEXTLINE(umbra-unit-time): std::atomic sums a count.
  std::atomic<std::int64_t> nanoseconds_{0};
  // When the wait in progress began, in nanoseconds of the steady clock,
  // or kNoWait.
  std::atomic<std::int64_t> began_{kNoWait};
};

// One device of a render node, with what it measures of itself.
struct NamedFigures {
  // The device's name on its render node: "cpu0", "gpu1".
  std::string device;
  // What its memory figures count.
  DeviceMemory memory = DeviceMemory::kRam;
  // Its figures.
  LiveFigures figures;
};

// A device's time waited, as one heartbeat heard it.
struct HeardWait {
  // The time waited, when the device measures it.
  std::optional<std::chrono::nanoseconds> waited;
  // When the heartbeat was heard.
  std::chrono::steady_clock::time_point heard;
};

// One device on the board.
struct LiveDevice {
  // The render node's host name, and its id in the run. A render node that
  // posts its own devices has identity::kNoRenderNode.
  quantity::HostName node;
  identity::RenderNodeId render_node = identity::kNoRenderNode;
  // The device and its figures.
  NamedFigures named;
  // When the figures were heard.
  std::chrono::steady_clock::time_point heard;
  // The device's wait at the heartbeat before, which the share waited
  // measures from. None at the render node's first heartbeat.
  std::optional<HeardWait> before;
};

// Puts `devices` on the board as the devices of render node `render_node`,
// on host `node`, heard at `heard`. They replace the render node's devices
// heard before, and keep each device's wait of then as its `before`.
void PostLiveDevices(identity::RenderNodeId render_node,
                     const quantity::HostName& node,
                     std::span<const NamedFigures> devices,
                     std::chrono::steady_clock::time_point heard);

// Takes the devices of render node `render_node` off the board.
void ForgetLiveDevices(identity::RenderNodeId render_node);

// Every device on the board, in no set order.
[[nodiscard]] std::vector<LiveDevice> ReadLiveDevices();

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
