// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The board of include/umbra/base/machine/live_devices.h: one list behind a
// mutex. The app orders the devices as it draws them.

#include "umbra/base/machine/live_devices.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/network.h"

namespace umbra::base::machine {
namespace {

// The board: its devices, and the mutex that guards them.
struct Board {
  std::mutex mutex;
  std::vector<LiveDevice> devices UMBRA_GUARDED_BY(mutex);
};

// The process's one board.
Board& TheBoard() {
  static Board board;
  return board;
}

}  // namespace

void PostLiveDevices(identity::RenderNodeId render_node,
                     const quantity::HostName& node,
                     std::span<const NamedFigures> devices,
                     std::chrono::steady_clock::time_point heard) {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  std::vector<LiveDevice> heard_devices;
  for (const NamedFigures& device : devices) {
    const auto earlier =
        std::ranges::find_if(board.devices, [&](const LiveDevice& posted) {
          return posted.render_node == render_node &&
                 posted.named.device == device.device;
        });
    heard_devices.push_back({
        .node = node,
        .render_node = render_node,
        .named = device,
        .heard = heard,
        .before = earlier == board.devices.end()
                      ? std::nullopt
                      : std::optional(HeardWait{
                            .waited = earlier->named.figures.waited,
                            .heard = earlier->heard,
                        }),
    });
  }
  std::erase_if(board.devices, [render_node](const LiveDevice& device) {
    return device.render_node == render_node;
  });
  board.devices.insert(board.devices.end(), heard_devices.begin(),
                       heard_devices.end());
}

void ForgetLiveDevices(identity::RenderNodeId render_node) {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  std::erase_if(board.devices, [render_node](const LiveDevice& device) {
    return device.render_node == render_node;
  });
}

std::vector<LiveDevice> ReadLiveDevices() {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  return board.devices;
}

}  // namespace umbra::base::machine
