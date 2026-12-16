// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render node measured of one frame, as it sends it to its
// coordinator (kFigures, include/umbra/remote/protocol.h): its raw
// figures, phase by phase and device by device, from which the coordinator
// alone writes the frame's summary, its line of the report and the hints
// (include/umbra/coordinator/frame_report.h)
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// Each phase counts in the frame it belongs to. A render node syncs frame
// N on its host while its devices render N−1, then commits N as N is
// announced, and renders it (include/umbra/remote/render_node.h): so the
// figures of N carry the sync of N, which ran during N−1, the commit of N
// and the render of N, and go once N is over, as N+1 is announced or the
// run ends; the load of the stage goes with the first frame the render
// node renders. A render node that leaves cleanly sends the figures of the
// frame it leaves with its leave.
//
//   host      sync N ──────┐                        sync N+1 ──┐
//   devices   render N−1 ──┤ commit N, render N ───────────────┤
//                          kFrame N                            kFrame N+1:
//                                                              N's figures
//
// A device's time waiting for work is the time it had no pass to render
// while the frame was current: its feed empty, waiting for a block of the
// coordinator's or for a product frame to end
// (include/umbra/coordinator/coordinator.h), and, once it has left the
// frame's last product, until the frame ends. The sync and the commit are
// not waits, nor is a frame the device sat out. A device that waits much
// has passes too few or too slow to come, which the cluster map shows
// (include/umbra/coordinator/frame_report.h).

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/device/commit_figures.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// One device's render of one product frame.
struct DeviceProductFigures {
  // The passes it rendered of it.
  std::uint32_t passes = 0;
  // The batches it took them in, and the time of one, the mean over them.
  std::uint32_t batches = 0;
  render::PhaseTime batch_time{};
  // Its time rendering it, from its first batch taken to its film handed
  // over, its waits for passes included.
  render::PhaseTime time{};
  // Of that time, its waits for passes of it.
  render::PhaseTime waiting{};
};

// One device of a render node over one frame.
struct DeviceFigures {
  // Its name on the render node ("cpu0", "gpu1").
  std::string name;
  // Whether the frame's render data fit it, or it sat the frame out.
  render::CommitFit fit = render::CommitFit::kFits;
  // Its commit of the frame (include/umbra/device/commit_figures.h): the
  // memory it holds, and what the commit copied and built.
  device::CommitFigures commit;
  // Its render of each product of the frame, by the product's index; empty
  // for a device that sat the frame out.
  std::vector<DeviceProductFigures> products;
  // Its time waiting for work over the frame: see the file's description.
  render::PhaseTime waiting{};
};

// A render node's figures of one frame, as kFigures carries them.
struct RenderNodeFigures {
  // The frame's number in the run.
  std::uint32_t frame = 0;
  // The load of the stage, with the first frame the render node renders;
  // none with every later one.
  std::optional<render::LoadStatistics> load;
  // The frame's sync on its host, which ran while the frame before
  // rendered.
  render::SyncStatistics sync;
  // The frame's commit: the change set's build, then the slowest device's
  // commit.
  render::PhaseTime commit{};
  // Each of its devices, in the order its join gave them.
  std::vector<DeviceFigures> devices;
  // The time its devices waited for passes while a film of theirs was
  // still being sent, summed over its devices: what the network-buffer
  // hint reads (include/umbra/render/hints.h).
  render::PhaseTime film_wait{};
  // The largest its kernel lets the connection's send buffer grow, which
  // carries its films; none over a transport in memory, or when its
  // kernel's limits cannot be read.
  std::optional<std::uint64_t> send_buffer_ceiling;
  // The frame's time on the render node, from the start of its sync to the
  // frame's end: the span `system` covers.
  render::PhaseTime time{};
  // Its peak resident set size since it started, read as the frame ends.
  std::uint64_t peak_rss_bytes = 0;
  // Its machine's state over the frame.
  core::SystemFigures system;
  // The network file system the scene's file is on, as it sees it
  // (core::NetworkFileSystemOf); empty on a local one.
  std::string scene_file_system;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
