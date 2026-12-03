// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the cluster map is read from the frames' reports, as
// include/umbra/coordinator/cluster_map.h describes it:
//
// 1. Each render node's row gathers, frame after frame, the passes folded
//    from its films, the frames in which a device sat out, whether it was
//    lost, and from each frame's figures, when it sent them, its sync,
//    commit, peak RSS and devices' held memory, and each device's passes,
//    time and waits; its time in the frame is its longest device's, or
//    the frame's render without figures.
// 2. The render nodes' passes then give their percentages of the render's,
//    and each render node's passes are split between its devices as their
//    figures' passes are, then its percentage between them, and 100%
//    between them, each by Hamilton's method, so that the rows add up.

#include "umbra/coordinator/cluster_map.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/apportion.h"
#include "umbra/core/number_format.h"
#include "umbra/core/plural.h"
#include "umbra/device/device.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::coordinator {
namespace {

// The seats of a whole percentage.
constexpr std::uint64_t kPercent = 100;

// `part` as a whole percentage of `whole`; 0 of a whole of nothing.
std::uint64_t PercentOf(render::PhaseTime part, render::PhaseTime whole) {
  if (whole.count() <= 0.0) {
    return 0;
  }
  return static_cast<std::uint64_t>(
      std::llround(std::max(part.count(), 0.0) / whole.count() *
                   static_cast<double>(kPercent)));
}

// `passes` per second of `time`; none of no time.
std::optional<double> RateOf(std::uint64_t passes, render::PhaseTime time) {
  if (time.count() <= 0.0) {
    return std::nullopt;
  }
  return static_cast<double>(passes) / time.count();
}

// A row's rate as the map shows it: "102.4 passes/s", or "no rate".
std::string RateText(std::optional<double> rate) {
  return rate.has_value() ? core::FormatRate(*rate, "passes")
                          : std::string("no rate");
}

// A device of a render node as the map gathers it, before the split.
struct DeviceSums {
  // Its row so far: name, kind, time and waits.
  DeviceRow row;
  // The passes its figures say it rendered, every frame's summed.
  std::uint64_t reported = 0;
};

// A render node as the map gathers it, before the percentages.
struct NodeSums {
  // Its row so far.
  RenderNodeRow row;
  // Its devices.
  std::vector<DeviceSums> devices;
  // The sums of its sync and commit over the frames it sent figures of.
  render::PhaseTime sync{};
  render::PhaseTime commit{};
};

// The device of `node` named `name`, added after the others when its join
// did not name it.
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

// The row of the render node of `frame`, added after the others the first
// time it takes part, with its devices as it joined.
NodeSums& NodeOf(std::vector<NodeSums>& nodes, const RenderNodeFrame& frame) {
  const auto found = std::ranges::find(
      nodes, frame.number, [](const NodeSums& one) { return one.row.number; });
  if (found != nodes.end()) {
    return *found;
  }
  NodeSums& added = nodes.emplace_back();
  added.row.number = frame.number;
  added.row.host = frame.host;
  for (const remote::NodeDevice& device : frame.devices) {
    DeviceSums& sums = added.devices.emplace_back();
    sums.row.name = device.name;
    sums.row.kind = device.kind;
  }
  return added;
}

// Adds `figures`' device to `sums`: its passes, its time on each product
// and its waits, those after its last product added to its time. Gives
// its time in the frame.
render::PhaseTime Add(DeviceSums& sums, const remote::DeviceFigures& figures) {
  render::PhaseTime time{};
  render::PhaseTime waiting_in_products{};
  for (const remote::DeviceProductFigures& product : figures.products) {
    sums.reported += product.passes;
    time += product.time;
    waiting_in_products += product.waiting;
  }
  time += std::max(figures.waiting - waiting_in_products, render::PhaseTime{});
  sums.row.time += time;
  sums.row.waiting += figures.waiting;
  return time;
}

// Adds `frame`, a render node's part of the frame `report`, to its sums.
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
                           [](const remote::DeviceFigures& device) {
                             return device.fit == render::CommitFit::kSatOut;
                           }));
  if (sat_out) {
    row.sat_out.push_back(report.time_code);
  }
  if (!frame.figures.has_value()) {
    row.render += report.render;
    return;
  }
  const remote::RenderNodeFigures& figures = *frame.figures;
  render::PhaseTime longest{};
  ++row.frames_with_figures;
  sums.sync += figures.sync.time;
  sums.commit += figures.commit;
  row.peak_rss_bytes = std::max(row.peak_rss_bytes, figures.peak_rss_bytes);
  for (const remote::DeviceFigures& device : figures.devices) {
    row.largest_held_bytes =
        std::max(row.largest_held_bytes, device.commit.held_bytes);
    longest = std::max(longest, Add(DeviceNamed(sums, device.name), device));
  }
  row.render += longest;
}

// `sums`' row, its means taken and its passes and percentage split between
// its devices as their figures' passes are.
RenderNodeRow Finished(NodeSums sums) {
  RenderNodeRow row = std::move(sums.row);
  if (row.frames_with_figures > 0) {
    row.sync = sums.sync / row.frames_with_figures;
    row.commit = sums.commit / row.frames_with_figures;
  }
  std::vector<std::uint64_t> reported;
  reported.reserve(sums.devices.size());
  std::uint64_t whole = 0;
  for (const DeviceSums& device : sums.devices) {
    reported.push_back(device.reported);
    whole += device.reported;
  }
  const std::vector<std::uint64_t> passes =
      core::Apportion(reported, whole, row.passes);
  const std::vector<std::uint64_t> of_render =
      core::Apportion(reported, whole, row.percent);
  const std::vector<std::uint64_t> of_node =
      core::Apportion(reported, whole, kPercent);
  for (std::size_t index = 0; index < sums.devices.size(); ++index) {
    DeviceRow& device =
        row.devices.emplace_back(std::move(sums.devices.at(index).row));
    device.passes = passes.at(index);
    device.percent_of_render = of_render.at(index);
    device.percent_of_render_node = of_node.at(index);
  }
  return row;
}

// The time code of a frame as the map names it: "1001", or "default".
std::string FrameName(std::optional<double> time_code) {
  return time_code.has_value() ? std::format("{}", *time_code)
                               : std::string("default");
}

// "; a device sat out frames 1001, 1003" of `row`; empty when none did.
std::string SatOutText(const RenderNodeRow& row) {
  if (row.sat_out.empty()) {
    return {};
  }
  std::string frames;
  for (const std::optional<double>& time_code : row.sat_out) {
    frames += (frames.empty() ? "" : ", ") + FrameName(time_code);
  }
  return std::format("; a device sat out {} {}",
                     core::Plural(row.sat_out.size(), "frame", "frames"),
                     frames);
}

// The row of `row`, a render node, without its devices' rows.
std::string NodeLine(const RenderNodeRow& row) {
  std::string line = std::format(
      "  {}, {} {}: {} {} ({}%), {}", row.Name(),
      core::FormatCount(row.devices.size()),
      core::Plural(row.devices.size(), "device", "devices"),
      core::FormatCount(row.passes), core::Plural(row.passes, "pass", "passes"),
      row.percent, RateText(row.Rate()));
  if (row.frames_with_figures > 0) {
    line += std::format(
        "; per frame sync {}, commit {}; peak RSS {}, {} at most on a device; "
        "waiting {} ({}%)",
        core::FormatDuration(row.sync), core::FormatDuration(row.commit),
        core::FormatBytes(row.peak_rss_bytes),
        core::FormatBytes(row.largest_held_bytes),
        core::FormatDuration(row.Waiting()), row.WaitingPercent());
  } else {
    line += "; no figures";
  }
  line += SatOutText(row);
  if (row.lost == RenderNodeRow::Lost::kYes) {
    line += "; lost";
  }
  return line + "\n";
}

// Whether `node`'s figures split its passes between its devices: they
// named a pass of one, or it has none to split.
bool IsSplit(const RenderNodeRow& node) {
  return node.passes == 0 ||
         std::ranges::any_of(node.devices, [](const DeviceRow& device) {
           return device.passes > 0;
         });
}

// The row of `device`, of the render node `node`.
std::string DeviceLine(const DeviceRow& device, const RenderNodeRow& node) {
  const std::string name =
      device.kind.has_value()
          ? std::format("{} ({})", device.name,
                        device::DeviceKindName(*device.kind))
          : device.name;
  if (node.frames_with_figures == 0 || !IsSplit(node)) {
    return std::format("    {}: no figures of its passes\n", name);
  }
  return std::format(
      "    {}: {} {} ({}% of the render, {}% of render node {}), {}; "
      "waiting {} ({}%)\n",
      name, core::FormatCount(device.passes),
      core::Plural(device.passes, "pass", "passes"), device.percent_of_render,
      device.percent_of_render_node, node.number, RateText(device.Rate()),
      core::FormatDuration(device.waiting), device.WaitingPercent());
}

}  // namespace

std::optional<double> DeviceRow::Rate() const { return RateOf(passes, time); }

std::uint64_t DeviceRow::WaitingPercent() const {
  return PercentOf(waiting, time);
}

std::string RenderNodeRow::Name() const {
  return std::format("render node {} ({})", number, host);
}

std::optional<double> RenderNodeRow::Rate() const {
  return RateOf(passes, render);
}

render::PhaseTime RenderNodeRow::Waiting() const {
  render::PhaseTime waiting{};
  for (const DeviceRow& device : devices) {
    waiting += device.waiting;
  }
  return waiting;
}

std::uint64_t RenderNodeRow::WaitingPercent() const {
  render::PhaseTime time{};
  for (const DeviceRow& device : devices) {
    time += device.time;
  }
  return PercentOf(Waiting(), time);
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
    passes.push_back(node.row.passes);
    map.passes += node.row.passes;
  }
  const std::vector<std::uint64_t> percents =
      core::Apportion(passes, map.passes, kPercent);
  for (std::size_t index = 0; index < nodes.size(); ++index) {
    NodeSums& node = nodes.at(index);
    node.row.percent = percents.at(index);
    map.render_nodes.push_back(Finished(std::move(node)));
  }
  return map;
}

std::string ClusterMapText(const ClusterMap& map) {
  std::string text = std::format(
      "Cluster map: {} {} on {} {}\n", core::FormatCount(map.passes),
      core::Plural(map.passes, "pass", "passes"),
      core::FormatCount(map.render_nodes.size()),
      core::Plural(map.render_nodes.size(), "render node", "render nodes"));
  for (const RenderNodeRow& node : map.render_nodes) {
    text += NodeLine(node);
    for (const DeviceRow& device : node.devices) {
      text += DeviceLine(device, node);
    }
  }
  return text;
}

}  // namespace umbra::coordinator
