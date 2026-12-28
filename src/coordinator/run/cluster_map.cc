// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node adds the reports of the frames up into the cluster
// map. The map is in include/umbra/coordinator/run/cluster_map.h.
//
// 1. Go through the frames, and gather for each render node:
//    a. the passes in its films;
//    b. the frames that a device sat out, and whether the render node is lost;
//    c. from its figures of the frame, if it sent them: its sync, commit and
//       peak RSS, and for each device the memory, the passes, the time and the
//       waits;
//    d. its time in the frame, which is that of its longest device. Without
//       figures, it is that of the frame's render.
// 2. Give each render node its percentage of all the passes.
// 3. Split the passes of each render node between its devices, in the
//    proportion of the passes in their figures. Split its percentage in the
//    same way.
//
// Steps 2 and 3 round with Hamilton's method, so the parts add up to the whole
// (include/umbra/base/quantity/apportion.h).

#include "umbra/coordinator/run/cluster_map.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/quantity/apportion.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"

namespace umbra::coordinator::run {
namespace {

// The share `part` is of `whole`. 0 when `whole` is empty.
base::quantity::Fraction ShareOf(contract::metric::PhaseTime part,
                                 contract::metric::PhaseTime whole) {
  return base::quantity::ShareOf(part.count(), whole.count());
}

// `passes` per second of `time`. None when `time` is 0.
std::optional<double> RateOf(base::quantity::PassTotal passes,
                             contract::metric::PhaseTime time) {
  if (time.count() <= 0.0) {
    return std::nullopt;
  }
  return static_cast<double>(passes.Value()) / time.count();
}

// A row's rate as the map shows it, such as "102.4 passes/s", or "no rate".
std::string RateText(std::optional<double> rate) {
  return rate.has_value() ? base::diagnostic::FormatRate(*rate, "passes")
                          : std::string("no rate");
}

// A device of a render node as the map gathers it, before the split.
struct DeviceSums {
  // The device's row so far: name, kind, time and waits.
  DeviceRow row;
  // The passes the device's figures say it rendered, summed over frames.
  base::quantity::PassTotal reported;
};

// A render node as the map gathers it, before the percentages.
struct NodeSums {
  // The render node's row so far.
  RenderNodeRow row;
  // The render node's percentage of the render's passes, a whole number.
  // Hamilton's method calls each hundredth a seat. The devices split it.
  std::uint64_t seats = 0;
  // The render node's devices, as the map gathers them.
  std::vector<DeviceSums> devices;
  // The time of the render node's syncs, added up over the frames that it sent
  // figures of.
  contract::metric::PhaseTime sync{};
  // The time of its commits, added up over the same frames.
  contract::metric::PhaseTime commit{};
};

// The device of `node` named `name`. A device the join did not name is
// added after the others.
DeviceSums& DeviceNamed(NodeSums& node, const std::string& name) {
  const auto found = std::ranges::find(
      node.devices, name, [](const DeviceSums& one) { return one.row.name; });
  if (found != node.devices.end()) {
    return *found;
  }
  DeviceSums& added = node.devices.emplace_back();
  added.row.name = name;
  return added;
}

// The sums of the render node of `frame`. The first time a render node takes
// part, its sums are added after the others, with the devices of its join.
NodeSums& NodeOf(std::vector<NodeSums>& nodes, const RenderNodeFrame& frame) {
  const auto found = std::ranges::find(
      nodes, frame.number, [](const NodeSums& one) { return one.row.number; });
  if (found != nodes.end()) {
    return *found;
  }
  NodeSums& added = nodes.emplace_back();
  added.row.number = frame.number;
  added.row.host = frame.host;
  for (const network::protocol::NodeDevice& device : frame.devices) {
    DeviceSums& sums = added.devices.emplace_back();
    sums.row.name = device.name;
    sums.row.kind = device.kind;
  }
  return added;
}

// Adds the device of `figures` to `sums`: its passes, its time on each
// product and its waits. The waits after its last product add to its time.
// Returns the device's time in the frame.
contract::metric::PhaseTime Add(
    DeviceSums& sums, const network::protocol::DeviceFigures& figures) {
  contract::metric::PhaseTime time{};
  contract::metric::PhaseTime waiting_in_products{};
  for (const network::protocol::DeviceProductFigures& product :
       figures.products) {
    sums.reported += base::quantity::TotalOf(product.passes);
    time += product.time;
    waiting_in_products += product.waiting;
  }
  time += std::max(figures.waiting - waiting_in_products,
                   contract::metric::PhaseTime{});
  sums.row.time += time;
  sums.row.waiting += figures.waiting;
  return time;
}

// Adds `frame`, a render node's part of the frame `report`, to the render
// node's sums.
void Add(NodeSums& sums, const RenderNodeFrame& frame,
         const FrameReport& report) {
  RenderNodeRow& row = sums.row;
  row.passes += frame.measures.passes;
  if (frame.lost == RenderNodeFrame::Lost::kYes) {
    row.lost = RenderNodeRow::Lost::kYes;
  }
  const bool sat_out =
      (frame.fit.has_value() && *frame.fit < frame.devices.size()) ||
      (frame.figures.has_value() &&
       std::ranges::any_of(frame.figures->devices,
                           [](const network::protocol::DeviceFigures& device) {
                             return device.fit ==
                                    contract::metric::CommitFit::kSatOut;
                           }));
  if (sat_out) {
    row.sat_out.push_back(report.time_code);
  }
  if (!frame.figures.has_value()) {
    row.render += report.render;
    return;
  }
  const network::protocol::RenderNodeFigures& figures = *frame.figures;
  if (figures.compile.has_value()) {
    row.compile =
        row.compile.value_or(contract::metric::PhaseTime{}) + *figures.compile;
  }
  contract::metric::PhaseTime longest{};
  row.frames_with_figures += base::quantity::FrameCount(1);
  sums.sync += figures.sync.time;
  sums.commit += figures.commit;
  row.peak_rss_bytes = std::max(row.peak_rss_bytes, figures.peak_rss_bytes);
  for (const network::protocol::DeviceFigures& device : figures.devices) {
    row.largest_held_bytes =
        std::max(row.largest_held_bytes, device.commit.held_bytes);
    longest = std::max(longest, Add(DeviceNamed(sums, device.name), device));
  }
  row.render += longest;
}

// The finished row of `sums`: the mean sync and commit per frame, and the
// passes and the percentage split between the devices.
RenderNodeRow Finished(NodeSums sums) {
  RenderNodeRow row = std::move(sums.row);
  if (const std::uint32_t frames = row.frames_with_figures.Value();
      frames > 0) {
    row.sync = sums.sync / frames;
    row.commit = sums.commit / frames;
  }
  // Hamilton's method shares out raw numbers.
  std::vector<std::uint64_t> reported;
  reported.reserve(sums.devices.size());
  std::uint64_t whole = 0;
  for (const DeviceSums& device : sums.devices) {
    reported.push_back(device.reported.Value());
    whole += device.reported.Value();
  }
  const std::vector<std::uint64_t> passes =
      base::quantity::Apportion(reported, whole, row.passes.Value());
  const std::vector<std::uint64_t> of_render =
      base::quantity::Apportion(reported, whole, sums.seats);
  for (std::size_t index = 0; index < sums.devices.size(); ++index) {
    DeviceRow& device =
        row.devices.emplace_back(std::move(sums.devices.at(index).row));
    device.passes = base::quantity::PassTotal(passes.at(index));
    device.share_of_render =
        base::quantity::FromHundredths(of_render.at(index));
  }
  return row;
}

// The time code of a frame as the map names it, such as "1001", or
// "default".
std::string FrameName(std::optional<base::quantity::TimeCode> time_code) {
  return time_code.has_value() ? std::format("{}", *time_code)
                               : std::string("default");
}

// The line of `row` that lists the frames a device sat out, such as
// "    a device sat out: frames 1001, 1003". Empty when no device sat out.
std::string SatOutText(const RenderNodeRow& row) {
  if (row.sat_out.empty()) {
    return {};
  }
  std::string frames;
  for (const std::optional<base::quantity::TimeCode>& time_code : row.sat_out) {
    frames += (frames.empty() ? "" : ", ") + FrameName(time_code);
  }
  return std::format(
      "    a device sat out: {} {}\n",
      base::diagnostic::Plural(row.sat_out.size(), "frame", "frames"), frames);
}

// The lines of `row`, a render node, without its devices' rows. A heading
// names the render node. Each figure follows on an indented line of its own.
std::string NodeLines(const RenderNodeRow& row) {
  std::string lines = std::format(
      "  {}, {} {}{}\n    passes: {} ({:.0}), {}\n", row.Name(),
      base::diagnostic::FormatCount(row.devices.size()),
      base::diagnostic::Plural(row.devices.size(), "device", "devices"),
      row.lost == RenderNodeRow::Lost::kYes ? ", lost" : "",
      base::diagnostic::FormatCount(row.passes.Value()), row.share,
      RateText(row.Rate()));
  if (row.compile.has_value()) {
    lines += std::format("    compile: {}, before the first frame\n",
                         base::diagnostic::FormatDuration(*row.compile));
  }
  if (row.frames_with_figures > base::quantity::FrameCount()) {
    lines += std::format(
        "    per frame: sync {}, commit {}\n"
        "    peak RSS: {}, {} at most on a device\n"
        "    waiting: {} ({:.0})\n",
        base::diagnostic::FormatDuration(row.sync),
        base::diagnostic::FormatDuration(row.commit), row.peak_rss_bytes,
        row.largest_held_bytes, base::diagnostic::FormatDuration(row.Waiting()),
        row.WaitingShare());
  } else {
    lines += "    figures: none\n";
  }
  return lines + SatOutText(row);
}

// Whether the figures of `node` split its passes between its devices. They
// do when they name a pass of a device, or when there is nothing to split.
bool IsSplit(const RenderNodeRow& node) {
  return node.passes == base::quantity::PassTotal() ||
         std::ranges::any_of(node.devices, [](const DeviceRow& device) {
           return device.passes > base::quantity::PassTotal();
         });
}

// The row of `device`, of the render node `node`.
std::string DeviceLine(const DeviceRow& device, const RenderNodeRow& node) {
  const std::string name =
      device.kind.has_value()
          ? std::format("{} ({})", device.name,
                        contract::metric::DeviceKindName(*device.kind))
          : device.name;
  if (node.frames_with_figures == base::quantity::FrameCount() ||
      !IsSplit(node)) {
    return std::format("    {}: no figures of its passes\n", name);
  }
  return std::format(
      "    {}: {} {} ({:.0}), {}, waiting {} ({:.0})\n", name,
      base::diagnostic::FormatCount(device.passes.Value()),
      base::diagnostic::Plural(device.passes.Value(), "pass", "passes"),
      device.share_of_render, RateText(device.Rate()),
      base::diagnostic::FormatDuration(device.waiting), device.WaitingShare());
}

}  // namespace

std::optional<double> DeviceRow::Rate() const { return RateOf(passes, time); }

base::quantity::Fraction DeviceRow::WaitingShare() const {
  return ShareOf(waiting, time);
}

std::string RenderNodeRow::Name() const {
  return std::format("render node {} ({})", number, host);
}

std::optional<double> RenderNodeRow::Rate() const {
  return RateOf(passes, render);
}

contract::metric::PhaseTime RenderNodeRow::Waiting() const {
  contract::metric::PhaseTime waiting{};
  for (const DeviceRow& device : devices) {
    waiting += device.waiting;
  }
  return waiting;
}

base::quantity::Fraction RenderNodeRow::WaitingShare() const {
  contract::metric::PhaseTime time{};
  for (const DeviceRow& device : devices) {
    time += device.time;
  }
  return ShareOf(Waiting(), time);
}

ClusterMap ClusterMapOf(std::span<const FrameReport> frames) {
  std::vector<NodeSums> nodes;
  for (const FrameReport& report : frames) {
    for (const RenderNodeFrame& frame : report.render_nodes) {
      Add(NodeOf(nodes, frame), frame, report);
    }
  }
  ClusterMap map;
  std::vector<std::uint64_t> passes;
  passes.reserve(nodes.size());
  for (const NodeSums& node : nodes) {
    passes.push_back(node.row.passes.Value());
    map.passes += node.row.passes;
  }
  const std::vector<std::uint64_t> seats = base::quantity::Apportion(
      passes, map.passes.Value(), base::quantity::kHundredths);
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    NodeSums& node = nodes.at(index);
    node.seats = seats.at(index);
    node.row.share = base::quantity::FromHundredths(node.seats);
    map.render_nodes.push_back(Finished(std::move(node)));
  }
  return map;
}

std::string ClusterMapText(const ClusterMap& map) {
  std::string text = std::format(
      "Cluster map: {} {} on {} {}\n",
      base::diagnostic::FormatCount(map.passes.Value()),
      base::diagnostic::Plural(map.passes.Value(), "pass", "passes"),
      base::diagnostic::FormatCount(map.render_nodes.size()),
      base::diagnostic::Plural(map.render_nodes.size(), "render node",
                               "render nodes"));
  for (const RenderNodeRow& node : map.render_nodes) {
    text += NodeLines(node);
    for (const DeviceRow& device : node.devices) {
      text += DeviceLine(device, node);
    }
  }
  return text;
}

}  // namespace umbra::coordinator::run
