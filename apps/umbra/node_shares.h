// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The shares of time that the render nodes of the machine were caught
// waiting on the disk or on the network mounts, for the IO line
// (apps/umbra/machine_lines.h).
//
// A render node's heartbeat carries the times its wait sampler caught since
// it started, and the coordinator node puts them on the process's board
// (include/umbra/base/machine/live_waits.h). A render node's share is the
// growth of a time between its last two heartbeats, over the time between
// them. Only the render nodes whose host is the sample's count: a render
// node of another machine waits on that machine's disk, not this one's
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

// The time a render node's sampler caught on one resource: the disk or the
// network.
using NodeTime =
    std::optional<std::chrono::nanoseconds> base::machine::NodeWaits::*;

// The largest share that a render node of `sample`'s host was caught
// waiting on the resource `time` picks, in whole hundredths. None without
// such a render node, or when none heard twice waited.
[[nodiscard]] std::optional<base::quantity::Fraction> NodesShare(
    const base::machine::MachineSample& sample, NodeTime time);

// Whether a render node of `newer`'s host was caught waiting on the resource
// `time` picks since `first`, the phase's first sample. A render node not in
// `first` counts from its first heartbeat.
[[nodiscard]] bool HasNodeWaitedSince(const base::machine::MachineSample& first,
                                      const base::machine::MachineSample& newer,
                                      NodeTime time);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
