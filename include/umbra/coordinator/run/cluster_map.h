// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster map: a table of what each render node, and each of its devices,
// did over a whole run. The coordinator node logs it when the run ends. This
// file owns it.
//
// The problem. Someone who renders on several machines wants to know which of
// them did the work, how fast each is, and which stood still. The report of
// each frame says it for that frame
// (include/umbra/coordinator/run/frame_report.h). With hundreds of frames,
// nobody adds that up by hand.
//
// The solution. The coordinator node adds the reports up, and measures nothing
// more:
//
//   Cluster map: 4,096 passes on 2 render nodes
//     render node 1 (render-01), 2 devices
//       passes: 3,072 (75%), 102.4 passes/s
//       compile: 8.12 s, before the first frame
//       per frame: sync 2.31 s, commit 312 ms
//       peak RSS: 9.77 GiB, 3.21 GiB at most on a device
//       waiting: 1.20 s (2%)
//       gpu0 (gpu): 2,048 passes (50%), 68.3 passes/s, waiting 0 ms (0%)
//       gpu1 (gpu): 1,024 passes (25%), 34.1 passes/s, waiting 1.20 s (4%)
//     render node 2 (render-02), 1 device, lost
//       passes: 1,024 (25%), 34.1 passes/s
//       ...
//
// Passes and percentages. A pass is one sample of every pixel
// (include/umbra/contract/pass/image_tile_counter.h). Each percentage is of all
// the passes of the render. Here the render nodes have 75% and 25%, which add
// up to 100%. The devices of render node 1 have 50% and 25%, which add up to
// its 75%. Rounding each percentage by itself would not always keep these sums.
// So they are rounded together (include/umbra/base/quantity/apportion.h).
//
// Rates. A rate is the passes over the time that the device or the render node
// took part in the render, with its waits. Here gpu0 took 30 s for 2,048
// passes, which is 68.3 per second. So the rates compare machines that joined
// at different times.
//
// Whose count. The passes of a render node are those in its films that the
// coordinator node folded. The figures of its devices only say how to split
// them. A render node that is lost, or leaves for a problem, sends no figures
// of the frame that it was in. The films that it had sent of that frame count
// all the same. They are split between its devices as those of the frames
// before. If it never sent any figures, nothing says how to split them, and the
// lines of its devices say "no figures of its passes".
//
// Time. A device takes part in a frame from its first batch of a product until
// it hands over its film of it, product after product. Its wait after the last
// product counts too. The time that it waits for passes is a part of that
// (include/umbra/network/protocol/render_node_figures.h).
//
// A render node takes part in a frame for as long as the device that takes part
// the longest. If it sent no figures of the frame, the time of the whole
// frame's render counts instead. Its line "waiting" adds up the waits of its
// devices, as a percentage of their times added up. Here that is 1.20 s of 60
// s, or 2%.

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/fraction.h"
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
  // that the join did not name, and only its figures do.
  std::optional<contract::metric::DeviceKind> kind;
  // The part of the render node's passes that this device rendered, as its
  // figures split them.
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
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // The render node's host, as the coordinator node names it.
  base::identity::HostName host;
  // The passes folded from the render node's films, over every frame.
  base::quantity::PassTotal passes;
  // Those passes as a share of the render's passes, in whole hundredths.
  base::quantity::Fraction share{0.0F};
  // The render node's time in the render. See the file description.
  contract::metric::PhaseTime render{};
  // The time the render node's devices took to compile their programs before
  // its first frame, as its figures say. None when they compiled none.
  std::optional<contract::metric::PhaseTime> compile;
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
  // The most memory that one of the render node's devices held after a commit,
  // as its figures say. 0 without any.
  base::quantity::Bytes largest_held_bytes{0};
  // The time code of each frame that a device of the render node sat out,
  // because its memory had no room for the frame. None stands for the default
  // time.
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
// newline. The first line is the heading of the map. Then each render node has
// a heading, with its figures and its devices indented below it.
[[nodiscard]] std::string ClusterMapText(const ClusterMap& map);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
