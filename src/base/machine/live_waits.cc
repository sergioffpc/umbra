// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The board of include/umbra/base/machine/live_waits.h: one list behind a
// mutex, one entry per render node.

#include "umbra/base/machine/live_waits.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"

namespace umbra::base::machine {
namespace {

// The board: its render nodes, and the mutex that guards them.
struct Board {
  std::mutex mutex;
  std::vector<LiveWaits> nodes UMBRA_GUARDED_BY(mutex);
};

// The process's one board.
Board& TheBoard() {
  static Board board;
  return board;
}

}  // namespace

void PostLiveWaits(identity::RenderNodeId render_node,
                   const identity::HostName& node, const NodeWaits& waits,
                   std::chrono::steady_clock::time_point heard) {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  const HeardWaits latest{.waits = waits, .heard = heard};
  const auto earlier =
      std::ranges::find(board.nodes, render_node, &LiveWaits::render_node);
  if (earlier == board.nodes.end()) {
    board.nodes.push_back({
        .node = node,
        .render_node = render_node,
        .latest = latest,
        .before = std::nullopt,
        .first = waits,
    });
    return;
  }
  earlier->node = node;
  earlier->before = earlier->latest;
  earlier->latest = latest;
}

void ForgetLiveWaits(identity::RenderNodeId render_node) {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  std::erase_if(board.nodes, [render_node](const LiveWaits& waits) {
    return waits.render_node == render_node;
  });
}

std::vector<LiveWaits> ReadLiveWaits() {
  Board& board = TheBoard();
  const std::scoped_lock lock(board.mutex);
  return board.nodes;
}

}  // namespace umbra::base::machine
