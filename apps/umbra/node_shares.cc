// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render nodes' shares of time waiting are computed. What they are is
// in apps/umbra/node_shares.h.
//
// For one resource of a sample:
// 1. Take the render nodes on the board whose host is the sample's.
// 2. Leave out one that was heard only once, since a growth needs two
//    heartbeats. Leave out one whose time did not grow. The sampler sees only
//    the waits on some file systems, so a growth of zero does not say that
//    nothing waited.
// 3. Divide each growth by the time between the two heartbeats, and keep the
//    largest share.

#include "node_shares.h"

#include <algorithm>
#include <chrono>
#include <optional>

#include "umbra/base/machine/live_waits.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/quantity/fraction.h"

namespace umbra::diagnostics {
namespace {

using base::machine::LiveWaits;
using base::machine::MachineSample;
using base::machine::NodeWaits;
using base::quantity::Fraction;

// The growth of the time that `time` picks, from `older` to `newer`. None
// when either lacks it. It is 0 when the time is smaller in `newer`.
std::optional<std::chrono::nanoseconds> Growth(const NodeWaits& older,
                                               const NodeWaits& newer,
                                               NodeTime time) {
  const std::optional<std::chrono::nanoseconds>& before = older.*time;
  const std::optional<std::chrono::nanoseconds>& after = newer.*time;
  if (!before.has_value() || !after.has_value()) {
    return std::nullopt;
  }
  return std::max(*after - *before, std::chrono::nanoseconds(0));
}

// The share of the time between `waits`' last two heartbeats that its
// render node was caught waiting on the resource `time` picks, in whole
// hundredths. None at its first heartbeat, without the time, or when the
// time did not grow.
std::optional<Fraction> NodeShare(const LiveWaits& waits, NodeTime time) {
  if (!waits.before.has_value() || waits.latest.heard <= waits.before->heard) {
    return std::nullopt;
  }
  const std::optional<std::chrono::nanoseconds> grown =
      Growth(waits.before->waits, waits.latest.waits, time);
  if (!grown.has_value() || grown->count() <= 0) {
    return std::nullopt;
  }
  const std::chrono::duration<double> span =
      waits.latest.heard - waits.before->heard;
  return base::quantity::RoundToHundredths(base::quantity::ShareOf(
      std::chrono::duration<double>(*grown).count(), span.count()));
}

}  // namespace

std::optional<Fraction> NodesShare(const MachineSample& sample, NodeTime time) {
  std::optional<Fraction> largest;
  for (const LiveWaits& waits : sample.node_waits) {
    if (waits.host != sample.host) {
      continue;
    }
    const std::optional<Fraction> share = NodeShare(waits, time);
    if (share.has_value() && (!largest.has_value() || *share > *largest)) {
      largest = share;
    }
  }
  return largest;
}

bool HasNodeWaitedSince(const MachineSample& first, const MachineSample& newer,
                        NodeTime time) {
  return std::ranges::any_of(newer.node_waits, [&](const LiveWaits& waits) {
    if (waits.host != newer.host) {
      return false;
    }
    const auto then = std::ranges::find(first.node_waits, waits.render_node,
                                        &LiveWaits::render_node);
    const NodeWaits& since =
        then == first.node_waits.end() ? waits.first : then->latest.waits;
    const std::optional<std::chrono::nanoseconds> grown =
        Growth(since, waits.latest.waits, time);
    return grown.has_value() && grown->count() > 0;
  });
}

}  // namespace umbra::diagnostics
