// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster map: what each render node, and each device inside it, did
// over the whole run. The coordinator node logs it at info when the run ends,
// after the last frame's summary line. The map comes from the frames'
// reports alone (include/umbra/coordinator/run/frame_report.h). So it says
// nothing that the summaries and `stats.<frame>.json` do not.
//
//   Cluster map: 4,096 passes on 2 render nodes
//     render node 1 (render-01), 2 devices
//       passes: 3,072 (75%), 102.4 passes/s
//       per frame: sync 2.31 s, commit 312 ms
//       peak RSS: 9.77 GiB, 3.21 GiB at most on a device
//       waiting: 1.20 s (2%)
//       cpu0 (cpu): 1,024 passes (25%), 34.1 passes/s, waiting 1.20 s (4%)
//       gpu0 (gpu): 2,048 passes (50%), 68.3 passes/s, waiting 0 ms (0%)
//     render node 2 (render-02), 1 device, lost
//       passes: 1,024 (25%), 34.1 passes/s
//       ...
//
// Each render node's figures sit on lines of their own under its heading.
// Each device's figures sit on one line.
//
// The percentages say which render nodes, and which devices inside each,
// rendered most of the render's passes. Each is a percentage of all the
// render's passes. The render nodes' percentages add up to 100%. Each render
// node's devices' percentages add up to the render node's own. Hamilton's
// method rounds them so (include/umbra/base/quantity/apportion.h).
//
// The rates say which render nodes and devices are fastest, whatever time
// each took part. A rate is the passes over the time it took part in the
// render, waits included.
//
// A render node's passes are those folded from its films, summed over every
// frame. The coordinator node measures them, and their sum is the render's. The
// render node's devices split those passes as their figures do. A device's
// figures give the passes it rendered, over every frame the render node
// sent figures of.
//
// A render node lost in the middle of a frame sends no figures of that
// frame. Yet the passes of its films folded before the loss count. Its
// devices split them by the figures it sent before the loss. A render node
// lost before it sent any figures has no split. Its devices' rows say so:
// "no figures of its passes". Otherwise the figures and the films count the
// same passes. So the split is exact for a render node that is never lost.
//
// A device's time in the render has two parts:
//
// - its time on each product of each frame, from its first batch to the
//   hand-over of its device film;
// - its waits after its last product.
//
// The device's time waiting for work is a part of that time
// (include/umbra/network/protocol/render_node_figures.h).
//
// A render node's time in a frame is that of its device longest in the
// frame. A render node may be lost in a frame before it sends figures of
// it. Then its time is the frame's render, from the frame's announcement to
// its last folded film. A render node's row sums its devices' waits, and
// their times.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/identity.h"
#include "umbra/base/quantity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/frame_report.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// One device of a render node over the run.
struct DeviceRow {
  // The device's name on the render node, such as "cpu0", as the render
  // node's join gives it.
  std::string name;
  // The device's kind, as the render node's join gives it. None for a device
  // that only its figures name.
  std::optional<contract::metric::DeviceKind> kind;
  // The device's share of the render node's passes, as its figures split
  // them.
  base::quantity::PassTotal passes;
  // Those passes as a share of the render's passes, in whole hundredths.
  base::quantity::Fraction share_of_render{0.0F};
  // The device's time in the render. See the file description.
  contract::metric::PhaseTime time{};
  // The part of `time` the device spent waiting for work.
  contract::metric::PhaseTime waiting{};

  // The device's passes per second of its time in the render. None before
  // the device takes part.
  [[nodiscard]] std::optional<double> Rate() const;
  // The device's waits as a share of its time in the render.
  [[nodiscard]] base::quantity::Fraction WaitingShare() const;
};

// One render node over the run.
struct RenderNodeRow {
  // The render node's number in the run, as the coordinator node names it.
  base::quantity::RenderNodeId number = base::quantity::kNoRenderNode;
  // The render node's host, as the coordinator node names it.
  base::quantity::HostName host;
  // The passes folded from the render node's films, over every frame.
  base::quantity::PassTotal passes;
  // Those passes as a share of the render's passes, in whole hundredths.
  base::quantity::Fraction share{0.0F};
  // The render node's time in the render. See the file description.
  contract::metric::PhaseTime render{};
  // The frames the render node sent figures of.
  base::quantity::FrameCount frames_with_figures;
  // The render node's mean sync per frame, over the frames with figures.
  // Zero without any.
  contract::metric::PhaseTime sync{};
  // The render node's mean commit per frame, over the frames with figures.
  // Zero without any.
  contract::metric::PhaseTime commit{};
  // The render node's largest peak RSS, as its figures say. 0 without any.
  base::quantity::Bytes peak_rss_bytes{0};
  // The most memory one of the render node's devices held after a commit,
  // as its figures say. 0 without any.
  base::quantity::Bytes largest_held_bytes{0};
  // The time code of each frame in which one of the render node's devices
  // sat out, because the frame's render data was too large for it. None
  // stands for the default time.
  std::vector<std::optional<base::quantity::TimeCode>> sat_out;
  // Whether the render node is lost: its connection closed, went silent or
  // was at fault. A render node that leaves, or stays to the end, is not
  // lost.
  enum class Lost : std::uint8_t { kNo, kYes };
  // Whether this render node is lost.
  Lost lost = Lost::kNo;
  // The render node's devices, in the order its join gives them. Their
  // passes are 0 when its figures name no pass of any device.
  std::vector<DeviceRow> devices;

  // How the map names the render node, such as "render node 2
  // (render-02)".
  [[nodiscard]] std::string Name() const;
  // The render node's passes per second of its time in the render. None
  // before the render node takes part.
  [[nodiscard]] std::optional<double> Rate() const;
  // The sum of the render node's devices' waits.
  [[nodiscard]] contract::metric::PhaseTime Waiting() const;
  // The devices' summed waits as a share of their summed times.
  [[nodiscard]] base::quantity::Fraction WaitingShare() const;
};

// The cluster map of a run.
struct ClusterMap {
  // The render's passes: those folded from every render node's films.
  base::quantity::PassTotal passes;
  // Every render node that takes part in a frame, in the order each first
  // takes part.
  std::vector<RenderNodeRow> render_nodes;
};

// The cluster map of the run whose frames' reports are `frames`, in order.
// See the file description.
[[nodiscard]] ClusterMap ClusterMapOf(std::span<const FrameReport> frames);

// The lines of `map` as the coordinator node logs them, each ending in a
// newline. A heading comes first. Then each render node's heading follows, with
// its figures and its devices' rows indented under it.
[[nodiscard]] std::string ClusterMapText(const ClusterMap& map);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
