// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Holds what each render device says of itself while it renders. The live
// progress draws a line per device from it
// (docs/adr/0074-the-progress-shows-the-machines-io.md).
//
// The problem. A device may stand still because no work reaches it. Another may
// run slower than it could, because it is too hot or draws too much power. The
// image still comes out right, only later, so nothing would tell the user while
// the render runs. The figures here tell.
//
// The figures. Each is absent when the device cannot read it:
//
// - The time the device waited for work, since it was made. The work is sample
//   passes: one pass is one sample of every pixel
//   (include/umbra/contract/pass/image_tile_counter.h). A render node's device
//   waits for the passes that the coordinator node hands out. The sum includes
//   the wait in progress. How much it grew in the last second is the share of
//   that second that the device waited
//   (include/umbra/base/machine/machine_sample.h).
// - The memory in use, and how much there is. For a CPU device, it is the
//   memory of its NUMA node (include/umbra/base/machine/node_figures.h). For a
//   GPU, it is the GPU's own memory, the VRAM.
// - Why the device runs slower than it could, if it does.
// - For a GPU, three shares of the last second: the time it was computing, the
//   time it was computing but slowed by its power or heat limit, and the time
//   that other processes took. The machine's GPU line shows their means over
//   the machine's GPUs. The device lines leave them out, because a GPU that is
//   busy near 100% is as it should be, and says nothing of one device.
//
// The board. The devices may be on several machines, and one process draws the
// progress: the coordinator node, which hands out the work. So the figures are
// collected in one place, the board. Every render node sends the coordinator
// node a heartbeat each second, a small message that says it is alive
// (include/umbra/network/protocol/liveness.h), and the figures of its devices
// travel with it:
//
//   render node 1 ─┐ heartbeats
//                  ├────────────▶ board ────▶ progress lines
//   render node 2 ─┘
//
// The coordinator node posts each heartbeat's figures on its board, and takes a
// render node off when that render node is gone. A render node also posts its
// own devices on the board of its own process, at each heartbeat. The board
// keeps the figures last heard. The app reads them and decides how they look.
// This module only holds them
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md).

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
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/fraction.h"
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
  // NOLINTNEXTLINE(custom-umbra-unit-time): std::atomic sums a count.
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
  identity::HostName node;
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
                     const identity::HostName& node,
                     std::span<const NamedFigures> devices,
                     std::chrono::steady_clock::time_point heard);

// Takes the devices of render node `render_node` off the board.
void ForgetLiveDevices(identity::RenderNodeId render_node);

// Every device on the board, in no set order.
[[nodiscard]] std::vector<LiveDevice> ReadLiveDevices();

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
