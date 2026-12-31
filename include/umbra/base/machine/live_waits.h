// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Holds how long each render node waited on files that the kernel's own
// counters miss, so that the live progress can count those waits
// (docs/adr/0077-a-hello-names-the-render-nodes-host.md).
//
// The problem. umbra looks at its own threads to find those that wait on a FUSE
// mount, a file system served from outside the kernel
// (include/umbra/base/machine/wait_sampler.h). A process sees only its own
// threads this way. But `umbra render` is two processes
// (docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md):
//
// - the coordinator node, which draws the live progress;
// - the render node that it starts, which loads the stage and reads the
//   textures.
//
// So the process that waits is not the one that shows the waits. A render node
// therefore sends its waits with its heartbeat, the small message that it sends
// each second (include/umbra/network/protocol/liveness.h). The coordinator node
// posts them on this board as each heartbeat arrives. It takes a render node
// off when that one leaves, is lost or is turned away. Heartbeats start when
// the render node gets the run, before it opens the stage. So the waits of the
// load show too.
//
// From totals to a share. What a heartbeat carries is a total since the render
// node's sampler started. So the board keeps two: the total of the last
// heartbeat, and that of the one before. Their difference over the time between
// them is the share of the time that the render node waited
// (include/umbra/base/machine/machine_sample.h).
//
// The IO line of the progress is about one machine. So it counts only the
// render nodes of its own machine. A render node elsewhere waits on that
// machine's disk, which the line does not show. The line shows the largest of
// the shares, and never adds them up, because the waits may overlap.
//
// The waits are of a whole render node, not of one device. The figures of the
// devices are on the board of include/umbra/base/machine/live_devices.h. The
// app decides how the figures look. This module only holds them
// (docs/adr/0061-core-reports-diagnostics-the-app-presents-them.md).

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
