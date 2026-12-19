// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The board of the render nodes' sampled waits: the time each render node's
// wait sampler caught its threads waiting on FUSE mounts
// (include/umbra/base/machine/wait_sampler.h,
// docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md).
//
// A process's wait sampler samples that process's threads alone. `umbra
// render` is two processes: the coordinator node draws the live progress,
// and the render node it forks loads the stage and reads the textures
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). So
// a render node's heartbeat carries its sampled waits, and the coordinator
// node posts them here as each heartbeat arrives. It forgets a render node
// that leaves, is lost or is turned away. A render node beats from the
// run on, so its waits come while it still opens its stage.
//
// The board holds a render node's waits at its last heartbeat and at the
// one before. The app's IO line takes, for each resource, the share of
// the time between the two that a render node of its own machine waited.
// It compares that share with its own, and never adds them up. A render
// node of another machine waits on that machine's disk, which the line does
// not show.
//
// The waits are a render node's, not a device's: the board of
// include/umbra/base/machine/live_devices.h holds the devices'. Core only
// holds the figures; the app presents them (docs/adr/0061-core-reports-
// diagnostics-the-app-presents-them.md).

#pragma once

#include <chrono>
#include <optional>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::machine {

// The time a render node's wait sampler caught its threads waiting, by
// resource, since the sampler started. Each is absent when the sampler has
// no source.
struct NodeWaits {
  // The time waited on the disk: on a virtiofs mount.
  std::optional<std::chrono::nanoseconds> disk;
  // The time waited on the network mounts: on a FUSE network mount.
  std::optional<std::chrono::nanoseconds> network;
};

// A render node's waits, as one heartbeat said them.
struct HeardWaits {
  // The times the heartbeat carried, cumulative from the sampler's start.
  NodeWaits waits;
  // When the heartbeat was heard.
  std::chrono::steady_clock::time_point heard;
};

// One render node on the board.
struct LiveWaits {
  // The host name of the render node's machine, as its hello named it. Only
  // a render node of the IO line's own host counts on it.
  identity::HostName host;
  // The render node's number in the run, which keys the board.
  identity::RenderNodeId render_node = identity::kNoRenderNode;
  // Its waits at its last heartbeat.
  HeardWaits latest;
  // Its waits at the heartbeat before, which a share measures from. None
  // at its first heartbeat.
  std::optional<HeardWaits> before;
  // Its waits at its first heartbeat. The growth since a phase began
  // measures from them, for a render node first heard after the phase began.
  NodeWaits first;
};

// Puts `waits` on the board as those of render node `render_node`, on host
// `host`, heard at `heard`. They replace the render node's waits heard
// before, which become its `before`.
void PostLiveWaits(identity::RenderNodeId render_node,
                   const identity::HostName& host, const NodeWaits& waits,
                   std::chrono::steady_clock::time_point heard);

// Takes render node `render_node` off the board.
void ForgetLiveWaits(identity::RenderNodeId render_node);

// Every render node on the board, in no set order.
[[nodiscard]] std::vector<LiveWaits> ReadLiveWaits();

}  // namespace umbra::base::machine

UMBRA_ASSUME_NONNULL_END
