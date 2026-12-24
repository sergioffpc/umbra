// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The share of the time that the render nodes of this machine were caught
// waiting on a disk or on the network, for the IO line of the progress
// (apps/umbra/machine_lines.h).
//
// The problem. `umbra render` draws the progress in one process, and renders in
// another, a render node. `umbra join` may run more render nodes on the
// machine. The kernel's counters miss the waits on some file systems, so each
// process looks at its own threads to find them
// (include/umbra/base/machine/wait_sampler.h). The process that draws cannot
// see the waits of the others.
//
// The solution. A render node sends the time that it waited with its heartbeat,
// the message it sends each second. The coordinator node keeps the last two on
// a board (include/umbra/base/machine/live_waits.h). The time is a total since
// the render node began to look, so its growth between two heartbeats is what
// the render node waited between them. That growth over the time between them
// is the render node's share:
//
//   heartbeat at     10.0 s    11.0 s
//   waited in all     4.1 s     4.6 s     0.5 s of 1 s: 50%
//
// Which render nodes count. Only those on the machine that the line is about. A
// render node elsewhere waits on a disk of its own machine
// (docs/adr/0077-a-hello-names-the-render-nodes-host.md).

#pragma once

#include <chrono>
#include <optional>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/quantity/fraction.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// Which of a render node's two times to read: that of its waits on the disk, or
// that of its waits on the network. It is a pointer to the member that holds
// the time.
using NodeTime =
    std::optional<std::chrono::nanoseconds> base::machine::NodeWaits::*;

// The largest share that a render node of `sample`'s host was caught waiting on
// the resource that `time` picks, in whole hundredths. None when no render node
// of the host waited between its last two heartbeats.
[[nodiscard]] std::optional<base::quantity::Fraction> NodesShare(
    const base::machine::MachineSample& sample, NodeTime time);

// Whether a render node of `newer`'s host was caught waiting on the resource
// that `time` picks since `first`, the phase's first sample. For a render node
// that is not in `first`, it is since its first heartbeat.
[[nodiscard]] bool HasNodeWaitedSince(const base::machine::MachineSample& first,
                                      const base::machine::MachineSample& newer,
                                      NodeTime time);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
