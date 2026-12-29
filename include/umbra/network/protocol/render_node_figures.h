// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The figures of a render node: what it measured of one frame. It sends them to
// its coordinator node (kFigures, include/umbra/network/protocol/protocol.h).
//
// The problem. The user wants to know why a frame took as long as it did. The
// answer lies with the render nodes, which do the work, and each knows only its
// own part. The coordinator node writes the report, and measures none of that
// work itself.
//
// The solution. Each render node sends its raw figures, phase by phase and
// device by device, and draws no conclusion from them. The coordinator node
// has those of all render nodes. From them, it alone writes the frame's
// summary, the report and the hints
// (include/umbra/coordinator/run/frame_report.h,
// docs/adr/0023-phases-are-timed-and-reported.md).
// include/umbra/contract/metric/frame_statistics.h says what the phases are.
//
// Which frame a phase belongs to. A render node works on two frames at once.
// Its host, the CPU side that reads the scene, prepares frame N while the
// devices still render frame N−1. That preparation is the sync. When the
// coordinator node announces frame N, the devices copy the frame into their
// memory, which is the commit, and render it:
//
//   host      sync N ──────┐                        sync N+1 ──┐
//   devices   render N−1 ──┤ commit N, render N ───────────────┤
//                          kFrame N                            kFrame N+1:
//                                                              N's figures
//
// A phase counts for the frame that it is for, not for the one that renders at
// the time. So the figures of N hold the sync, the commit and the render of N,
// although the sync of N ran during N−1.
//
// When they go. The figures of N go once N is over: when N+1 is announced, or
// when the run ends. A render node that was asked to leave sends those of its
// last frame in its kBye. The load, which opens the scene's files, happens once
// per run, and so does the compile of the devices' programs, after it. Their
// figures go with the first frame that the render node renders.
//
// Waiting for work. A device waits for work while a frame is current and the
// device has no pass to render. That happens in two cases:
//
// - The device has rendered all the passes at hand. It waits for a zone from
//   the coordinator node, or for the product frame to end
//   (include/umbra/coordinator/run/coordinator_node.h).
// - The device has finished the last product of the frame, and waits for the
//   next frame.
//
// The sync and the commit are not waits, and neither is a frame that the device
// sat out because its data did not fit. A device that waits much gets too few
// passes, or gets them too late. The cluster map in the report shows it.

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
  // The mean time of a batch.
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
  // The time the devices took to compile their programs, after the load
  // (include/umbra/device/pipeline/device.h). It comes with the first frame,
  // as the load does, and only when a device compiled them.
  std::optional<contract::metric::PhaseTime> compile;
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
  // the devices (src/network/service/film_waits.h). A long one may mean
  // that films leave too slowly. The network-buffer hint reads it
  // (include/umbra/contract/metric/hints.h).
  contract::metric::PhaseTime film_wait{};
  // The aside wait: the time the devices waited after they stepped aside, to
  // leave the last passes of a product to faster devices,
  // while a partial film of theirs was still going out, summed over the
  // devices
  // (docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md).
  // The other devices rendered meanwhile, so no hint reads it.
  contract::metric::PhaseTime aside_wait{};
  // The largest size the kernel lets the connection's send buffer grow to:
  // the memory where bytes wait to leave the machine, the films' among them
  // (include/umbra/network/transport/tcp_transport.h). None for a transport in
  // memory, or when the kernel's limits cannot be read.
  std::optional<base::quantity::Bytes> send_buffer_ceiling;
  // The frame's time on the render node, from the start of its sync to the
  // frame's end. `system` covers the same span.
  contract::metric::PhaseTime time{};
  // The render node's peak resident set size (RSS) since it started: the most
  // of the machine's memory it held at once. Read as the frame ends.
  base::quantity::Bytes peak_rss_bytes{0};
  // The render node's resident set size once its devices commit the frame,
  // while the host copies are still held; 0 when unknown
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
