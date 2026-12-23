// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render node measured of one frame, as it sends the figures to its
// coordinator node (kFigures, include/umbra/network/protocol/protocol.h). The
// figures are raw, phase by phase and device by device. From them the
// coordinator node alone writes the frame's summary, its line of the report and
// the hints (include/umbra/coordinator/run/frame_report.h,
// docs/adr/0023-phases-are-timed-and-reported.md).
//
// Each phase counts in the frame it belongs to. A render node syncs frame N
// on its host while its devices render N−1. It commits N as N is announced,
// then renders N (include/umbra/network/service/render_node.h). So the figures
// of N carry three phases:
//
// - the sync of N, which ran during N−1;
// - the commit of N;
// - the render of N.
//
// The figures of N go once N is over, as N+1 is announced or the run ends.
// The load of the stage goes with the first frame the render node renders. A
// render node that leaves cleanly sends the figures of the frame it leaves
// with its leave.
//
//   host      sync N ──────┐                        sync N+1 ──┐
//   devices   render N−1 ──┤ commit N, render N ───────────────┤
//                          kFrame N                            kFrame N+1:
//                                                              N's figures
//
// A device's time waiting for work is the time it had no pass to render
// while the frame was current. The device waits in two cases:
//
// - its feed is empty, and it waits for a block from the coordinator node or
//   for a product frame to end
//   (include/umbra/coordinator/run/coordinator_node.h);
// - it has left the frame's last product, and waits until the frame ends.
//
// The sync and the commit are not waits, nor is a frame the device sat out.
// A device that waits much gets passes too few, or too slowly. The cluster
// map shows it (include/umbra/coordinator/run/frame_report.h).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/ray_counts.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// One device's render of one product frame.
struct DeviceProductFigures {
  // The passes the device rendered of the product frame.
  base::quantity::PassCount passes;
  // The batches the device took the passes in.
  base::quantity::BatchCount batches;
  // The time of one batch, the mean over the batches.
  contract::metric::PhaseTime batch_time{};
  // The device's time rendering the product frame. It runs from the first
  // batch taken to the device film handed over, waits for passes included.
  contract::metric::PhaseTime time{};
  // The part of `time` the device spent waiting for passes.
  contract::metric::PhaseTime waiting{};
  // The samples the device dropped of the product frame as not finite
  // (include/umbra/render/backend/integrator/pixel_sums.h).
  base::quantity::SampleTotal dropped_samples;
  // The rays the device traced of the product frame, by kind
  // (include/umbra/contract/pass/ray_counts.h).
  contract::pass::RayCounts rays;
};

// One device of a render node over one frame.
struct DeviceFigures {
  // The device's name on the render node ("cpu0", "gpu1").
  std::string name;
  // Whether the frame's render data fit the device, or the device sat the
  // frame out.
  contract::metric::CommitFit fit = contract::metric::CommitFit::kFits;
  // The device's commit of the frame
  // (include/umbra/contract/metric/commit_figures.h): the memory it holds, and
  // what the commit copied and built.
  contract::metric::CommitFigures commit;
  // The device's render of each product of the frame, by the product's
  // index. It is empty for a device that sat the frame out.
  std::vector<DeviceProductFigures> products;
  // The device's time waiting for work over the frame. See the file's
  // description.
  contract::metric::PhaseTime waiting{};
};

// A render node's figures of one frame, as kFigures carries them.
struct RenderNodeFigures {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The load of the stage. It comes with the first frame the render node
  // renders, and is empty with every later one.
  std::optional<contract::metric::LoadStatistics> load;
  // The frame's sync on the host, which ran while the frame before
  // rendered.
  contract::metric::SyncStatistics sync;
  // The frame's commit: the change set's build, then the slowest device's
  // commit.
  contract::metric::PhaseTime commit{};
  // Each device of the render node, in the order its join gave them.
  std::vector<DeviceFigures> devices;
  // The film wait: the time the devices waited for passes, with none at
  // hand, while a partial film of theirs was still going out, summed over
  // the devices. The network-buffer hint reads it
  // (include/umbra/contract/metric/hints.h).
  contract::metric::PhaseTime film_wait{};
  // The aside wait: the time the devices waited after they stepped aside,
  // while a partial film of theirs was still going out, summed over the
  // devices
  // (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
  // The other devices rendered meanwhile, so no hint reads it.
  contract::metric::PhaseTime aside_wait{};
  // The largest size the kernel lets the connection's send buffer grow to.
  // The send buffer carries the partial films. It is empty over a
  // transport in memory, or when the kernel's limits cannot be read.
  std::optional<base::quantity::Bytes> send_buffer_ceiling;
  // The frame's time on the render node, from the start of its sync to the
  // frame's end. `system` covers the same span.
  contract::metric::PhaseTime time{};
  // The render node's peak resident set size since it started, read as the
  // frame ends.
  base::quantity::Bytes peak_rss_bytes{0};
  // The render node's resident set size once its devices committed the
  // frame, while the host copies were still held; 0 when unknown
  // (include/umbra/contract/metric/frame_statistics.h, CommitStatistics).
  base::quantity::Bytes rss_bytes{0};
  // The part of rss_bytes that no figure counts: the RSS less the host
  // copies and the bytes the CPU devices hold, never below 0. A GPU's bytes
  // are not in the RSS, so they are not taken out. The rest holds the USD
  // stage, Hydra, OSL and what the libraries keep for themselves.
  base::quantity::Bytes uncounted_bytes{0};
  // The machine's state over the frame.
  base::machine::SystemFigures system;
  // The file system the scene's file is on, as the render node sees it
  // (base::machine::FileSystemOf).
  base::machine::FileSystem scene_file_system;
};

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
