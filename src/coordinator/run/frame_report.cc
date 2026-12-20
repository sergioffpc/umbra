// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node sums up a frame from what it measured and what its
// render nodes sent. What each part says is in
// include/umbra/coordinator/run/frame_report.h.
//
// 1. The hints:
//    a. The coordinator node's own frame statistics: its peak RSS, the frame's
//       time and each product's write. They are read with its system and
//       the checkpoints it wrote.
//    b. Each render node's figures, made into frame statistics of its own:
//       its sync, commit and peak RSS over its span. They are read with its
//       system and its load, and each hint names the render node.
//    c. Each device's slowdowns, from the render node's heartbeats, against
//       the device's render time from its figures. Then each device's passes,
//       against those of the render node's fastest device that the frame
//       fit.
//    d. Each connection's link: the devices' render time and film wait,
//       against the smaller of the two kernels' buffer ceilings.
//    e. Each render node's films against the coordinator node's budget for
//       them, when its T is held at the longest.
//    f. The frame's passes against the devices the frame fit.
// 2. The line of the report: the objects of the frame statistics, as
//    include/umbra/contract/metric/report_json.h writes them. Each object has
//    one owner.

#include "umbra/coordinator/run/frame_report.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/tcp_transport.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Member;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::diagnostic::FormatCount;
using ::umbra::base::diagnostic::FormatDuration;
using ::umbra::base::diagnostic::Plural;
using ::umbra::contract::metric::SecondsOf;
using ::umbra::network::protocol::RenderNodeFigures;

// The coordinator node's figures of `report` as frame statistics, for the hints
// about its own machine. They are the frame's time, the peak RSS and each
// product's write.
contract::metric::FrameStatistics CoordinatorNodeStatisticsOf(
    const FrameReport& report) {
  contract::metric::FrameStatistics frame;
  frame.time_code = report.time_code;
  frame.time = report.time;
  frame.peak_rss_bytes = report.peak_rss_bytes;
  for (const ProductReport& product : report.products) {
    contract::metric::ProductStatistics& statistics =
        frame.products.emplace_back();
    statistics.file = product.file;
    statistics.write = product.write;
  }
  return frame;
}

// A render node's `figures` as frame statistics, for the hints about its
// machine. They are its span, its peak RSS, its sync and its commit.
contract::metric::FrameStatistics NodeStatisticsOf(
    const RenderNodeFigures& figures) {
  contract::metric::FrameStatistics frame;
  frame.time = figures.time;
  frame.peak_rss_bytes = figures.peak_rss_bytes;
  frame.sync = figures.sync;
  frame.commit.time = figures.commit;
  return frame;
}

// The time `device` spent rendering the frame, summed over its products.
contract::metric::PhaseTime RenderingOf(
    const network::protocol::DeviceFigures& device) {
  contract::metric::PhaseTime rendering{};
  for (const network::protocol::DeviceProductFigures& product :
       device.products) {
    rendering += product.time;
  }
  return rendering;
}

// The render node's devices' time rendering the frame, summed.
contract::metric::PhaseTime RenderingOf(const RenderNodeFigures& figures) {
  contract::metric::PhaseTime rendering{};
  for (const network::protocol::DeviceFigures& device : figures.devices) {
    rendering += RenderingOf(device);
  }
  return rendering;
}

// The smaller of the ceilings that are known. None when neither is known.
std::optional<base::quantity::Bytes> SmallerOf(
    std::optional<base::quantity::Bytes> one,
    std::optional<base::quantity::Bytes> other) {
  if (!one.has_value()) {
    return other;
  }
  if (!other.has_value()) {
    return one;
  }
  return std::min(*one, *other);
}

// The connection of `node` as the network hints read it. `node` sent
// `figures`.
contract::metric::NodeLink LinkOf(const RenderNodeFrame& node,
                                  const RenderNodeFigures& figures) {
  return {
      .render_node = node.host,
      .rendering = RenderingOf(figures),
      .film_wait = figures.film_wait,
      .received_bytes = node.measures.received_bytes,
      .segments_sent = node.measures.segments_sent,
      .segments_retransmitted = node.measures.segments_retransmitted,
      .buffer_wanted = network::transport::kBufferSize,
      .buffer_ceiling = SmallerOf(figures.send_buffer_ceiling,
                                  node.measures.receive_buffer_ceiling),
  };
}

// The slowdowns that `node`'s heartbeats said of the device named `name`.
// Null when they never said whether it was slowed down.
const DeviceSlowdowns* UMBRA_NULLABLE SlowdownsOf(const RenderNodeFrame& node,
                                                  const std::string& name) {
  const auto found = std::ranges::find(node.measures.slowdowns, name,
                                       &DeviceSlowdowns::device);
  return found == node.measures.slowdowns.end() ? nullptr : &*found;
}

// The device-throttled hints of the devices of `node`, which sent
// `figures`, in the order of the devices.
std::vector<contract::metric::Hint> ThrottledHintsOf(
    const RenderNodeFrame& node, const RenderNodeFigures& figures) {
  std::vector<contract::metric::Hint> hints;
  for (const network::protocol::DeviceFigures& device : figures.devices) {
    const DeviceSlowdowns* const slowdowns = SlowdownsOf(node, device.name);
    if (slowdowns == nullptr) {
      continue;
    }
    if (auto hint = contract::metric::DeviceThrottledHint({
            .render_node = node.host,
            .device = device.name,
            .rendering = RenderingOf(device),
            .thermal = slowdowns->thermal,
            .power = slowdowns->power,
        })) {
      hints.push_back(*std::move(hint));
    }
  }
  return hints;
}

// The passes each device of `node` that the frame fit rendered, as the
// device-share rule reads them. `node` sent `figures`.
contract::metric::DeviceShares SharesOf(const RenderNodeFrame& node,
                                        const RenderNodeFigures& figures) {
  contract::metric::DeviceShares shares{
      .render_node = node.host,
      .rendering = {},
      .devices = {},
  };
  for (const network::protocol::DeviceFigures& device : figures.devices) {
    if (device.fit != contract::metric::CommitFit::kFits) {
      continue;
    }
    base::quantity::PassTotal passes;
    for (const network::protocol::DeviceProductFigures& product :
         device.products) {
      passes += base::quantity::TotalOf(product.passes);
    }
    shares.devices.push_back({.device = device.name, .passes = passes});
    shares.rendering = std::max(shares.rendering, RenderingOf(device));
  }
  return shares;
}

// The hints about the machine of `node`, its devices and its connection.
// Each hint names the render node.
std::vector<contract::metric::Hint> NodeHintsOf(const RenderNodeFrame& node) {
  std::vector<contract::metric::Hint> hints;
  if (!node.figures.has_value()) {
    return hints;
  }
  const RenderNodeFigures& figures = *node.figures;
  const contract::metric::HintContext context{
      .system = figures.system,
      .load = figures.load,
      .scene_file_system = figures.scene_file_system,
      .product_file_systems = {},
      .checkpoints = {},
      .checkpoint_file_system = {},
  };
  for (contract::metric::Hint& hint :
       contract::metric::HintsOf(NodeStatisticsOf(figures), context)) {
    hint.render_node = node.host;
    hints.push_back(std::move(hint));
  }
  std::ranges::move(ThrottledHintsOf(node, figures), std::back_inserter(hints));
  std::ranges::move(contract::metric::DeviceShareHints(SharesOf(node, figures)),
                    std::back_inserter(hints));
  for (contract::metric::Hint& hint :
       contract::metric::LinkHintsOf(LinkOf(node, figures))) {
    hints.push_back(std::move(hint));
  }
  return hints;
}

// The film-interval hint of `node`, in a run of `frames` frames. It weighs
// the render node's films against the coordinator node's budget. It fires only
// when the render node's T is held at the longest.
std::optional<contract::metric::Hint> FilmIntervalHintOf(
    const RenderNodeFrame& node, base::quantity::FrameCount frames) {
  const NodeMeasures& measures = node.measures;
  if (!measures.film_interval_held.has_value() ||
      !measures.film_cost.has_value()) {
    return std::nullopt;
  }
  const FilmInterval& held = *measures.film_interval_held;
  return contract::metric::FilmIntervalHint({
      .render_node = node.host,
      .film = *measures.film_cost,
      .fold = measures.folding_cost.value_or(contract::metric::PhaseTime()),
      .wanted = held.wanted,
      .render_nodes = held.render_nodes,
      .longest = kLongestFilmInterval,
      .budget = kFilmBudget,
      .frames = frames,
  });
}

// The number of devices of `node` that the frame fit, as its kCommitted
// says. The frame may end before the kCommitted reaches the coordinator node.
// Then the render node's own figures say it. None when it sent neither.
std::optional<base::quantity::DeviceCount> DevicesFitOf(
    const RenderNodeFrame& node) {
  if (node.fit.has_value()) {
    return base::quantity::DeviceCount(*node.fit);
  }
  if (!node.figures.has_value()) {
    return std::nullopt;
  }
  return base::quantity::DeviceCount(
      static_cast<std::uint32_t>(std::ranges::count(
          node.figures->devices, contract::metric::CommitFit::kFits,
          &network::protocol::DeviceFigures::fit)));
}

// The frame's passes against the devices the frame fit, over every render
// node that committed it. A render node still committing when another
// renders the last pass counts too. Its devices would have had no pass
// either.
contract::metric::PassSpread SpreadOf(const FrameReport& report) {
  contract::metric::PassSpread spread{
      .passes = {},
      .devices = base::quantity::DeviceCount(),
      .render = report.render,
      .announced = {},
  };
  for (const ProductReport& product : report.products) {
    spread.passes += base::quantity::TotalOf(
        base::quantity::PassesOf(product.samples_per_pixel));
  }
  for (const RenderNodeFrame& node : report.render_nodes) {
    if (const auto fit = DevicesFitOf(node); fit.has_value()) {
      spread.devices += *fit;
      spread.announced.emplace_back(
          static_cast<std::uint32_t>(node.devices.size()));
    }
  }
  return spread;
}

// The name of `fit` in the report.
std::string_view FitName(contract::metric::CommitFit fit) {
  return fit == contract::metric::CommitFit::kFits ? "fits" : "sat_out";
}

// A device's render of a product: its passes, its batches and their mean
// time, its time, and the part of that time spent waiting for work.
Value DeviceProductOf(const network::protocol::DeviceProductFigures& product) {
  return Object{
      {.name = "passes", .value = product.passes.Value()},
      {.name = "batches", .value = product.batches},
      {
          .name = "batch_seconds",
          .value = product.batches > base::quantity::BatchCount()
                       ? Value(SecondsOf(product.batch_time))
                       : Value(),
      },
      {.name = "seconds", .value = SecondsOf(product.time)},
      {.name = "waiting_seconds", .value = SecondsOf(product.waiting)},
  };
}

// The samples `device` dropped over the frame, summed over its products.
base::quantity::SampleTotal DroppedBy(
    const network::protocol::DeviceFigures& device) {
  base::quantity::SampleTotal dropped;
  for (const network::protocol::DeviceProductFigures& product :
       device.products) {
    dropped += product.dropped_samples;
  }
  return dropped;
}

// The time `slowdowns`' device was slowed down, in seconds. Null when its
// heartbeats could not say, without `slowdowns`.
Value ThrottledSecondsOf(const DeviceSlowdowns* UMBRA_NULLABLE slowdowns) {
  return slowdowns == nullptr
             ? Value()
             : SecondsOf(slowdowns->thermal + slowdowns->power);
}

// The name of the reason that slowed `slowdowns`' device down longest:
// "thermal" or "power". Null when no heartbeat said it was slowed down, or
// without `slowdowns`.
Value ThrottleReasonOf(const DeviceSlowdowns* UMBRA_NULLABLE slowdowns) {
  if (slowdowns == nullptr) {
    return {};
  }
  return contract::metric::TextOrNull(
      std::string(contract::metric::ThrottleReasonOf(slowdowns->thermal,
                                                     slowdowns->power)));
}

// A device's part of the frame on a render node. It holds the device's name
// and kind, its fit and its commit. It also holds its passes and render of
// each product, its time waiting for work, and its time slowed down with
// the reason, from `node`'s heartbeats.
Value DeviceOf(const network::protocol::DeviceFigures& device,
               const RenderNodeFrame& node) {
  const std::vector<network::protocol::NodeDevice>& joined = node.devices;
  const DeviceSlowdowns* const slowdowns = SlowdownsOf(node, device.name);
  const auto found = std::ranges::find(joined, device.name,
                                       &network::protocol::NodeDevice::name);
  std::uint64_t passes = 0;
  Array products;
  products.reserve(device.products.size());
  for (const network::protocol::DeviceProductFigures& product :
       device.products) {
    passes += product.passes.Value();
    products.emplace_back(DeviceProductOf(product));
  }
  return Object{
      {.name = "name", .value = device.name},
      {
          .name = "kind",
          .value = found == joined.end()
                       ? Value()
                       : Value(contract::metric::DeviceKindName(found->kind)),
      },
      {.name = "fit", .value = FitName(device.fit)},
      {
          .name = "commit",
          .value = contract::metric::DeviceCommitOf({
              .name = device.name,
              .figures = device.commit,
              .fit = device.fit,
          }),
      },
      {.name = "passes", .value = passes},
      {.name = "dropped_samples", .value = DroppedBy(device)},
      {.name = "products", .value = std::move(products)},
      {.name = "waiting_seconds", .value = SecondsOf(device.waiting)},
      {.name = "throttled_seconds", .value = ThrottledSecondsOf(slowdowns)},
      {.name = "throttle_reason", .value = ThrottleReasonOf(slowdowns)},
  };
}

// The state of a machine over the frame: the coordinator node's or a render
// node's.
Value SystemOf(const base::machine::SystemFigures& system) {
  return Object{
      {.name = "major_faults", .value = system.major_faults},
      {
          .name = "memory_stalled_seconds",
          .value = system.memory_stalled.has_value()
                       ? Value(system.memory_stalled->count())
                       : Value(),
      },
      {
          .name = "memory_limit_bytes",
          .value = system.memory_limit.has_value() ? Value(*system.memory_limit)
                                                   : Value(),
      },
      {.name = "memory_limit_reached", .value = system.memory_limit_reached},
      {
          .name = "cpu_limit",
          .value =
              system.cpu_limit.has_value() ? Value(*system.cpu_limit) : Value(),
      },
      {.name = "throttled_seconds", .value = system.throttled.count()},
      {.name = "cpus", .value = system.cpus},
      {
          .name = "cpu_pressure_seconds",
          .value = system.cpu_pressure.has_value()
                       ? Value(system.cpu_pressure->count())
                       : Value(),
      },
      {
          .name = "cpu_usage_seconds",
          .value = system.cpu_usage.has_value()
                       ? Value(system.cpu_usage->count())
                       : Value(),
      },
  };
}

// The members of the entry of `node`. Its number and host come first. Then
// come the coordinator node's measures of it:
//
// - the passes and films folded;
// - the bytes received;
// - the rate;
// - the passes returned;
// - the mean film interval and the mean film cost.
//
// Each measure is null when the render node has none.
Object MeasuresOf(const RenderNodeFrame& node) {
  const NodeMeasures& measures = node.measures;
  return Object{
      {.name = "number", .value = std::to_underlying(node.number)},
      {.name = "host", .value = std::string(node.host.Text())},
      {.name = "passes", .value = measures.passes.Value()},
      {.name = "films", .value = measures.films},
      {.name = "received_bytes", .value = measures.received_bytes},
      {
          .name = "rate",
          .value = measures.rate.has_value() ? Value(*measures.rate) : Value(),
      },
      {
          .name = "passes_returned",
          .value = measures.passes_returned.Value(),
      },
      {
          .name = "film_interval_seconds",
          .value = measures.film_interval.has_value()
                       ? Value(measures.film_interval->count())
                       : Value(),
      },
      {
          .name = "film_seconds",
          .value = measures.film_cost.has_value()
                       ? Value(measures.film_cost->count())
                       : Value(),
      },
  };
}

// A product of the frame: its file and pixels, its samples per pixel, its
// folded films, its denoise when it has one, and its write.
Value ProductOf(const ProductReport& product) {
  Object members{
      {.name = "file", .value = product.file},
      {.name = "pixels", .value = product.pixels},
      {
          .name = "render",
          .value =
              Object{
                  {
                      .name = "samples_per_pixel",
                      .value = product.samples_per_pixel.Value(),
                  },
                  {.name = "films", .value = product.films},
              },
      },
  };
  if (product.denoise.has_value()) {
    members.push_back({
        .name = "denoise",
        .value = contract::metric::DenoiseOf(*product.denoise),
    });
  }
  members.push_back(
      {.name = "write", .value = contract::metric::WriteOf(product.write)});
  return members;
}

// The name of the frame of `report` in a log line: "Frame 1001", or "Frame
// default" for the stage's default time.
std::string FrameNameOf(const FrameReport& report) {
  return report.time_code.has_value()
             ? std::format("Frame {}", *report.time_code)
             : std::string("Frame default");
}

// A render node that sent its figures of the frame, and those figures.
struct Sent {
  // The render node, owned by the frame's report.
  const RenderNodeFrame* node;
  // The render node's figures, owned by `node`.
  const RenderNodeFigures* figures;
};

// The render nodes of `nodes` that sent their figures of the frame.
std::vector<Sent> SentOf(const std::vector<RenderNodeFrame>& nodes) {
  std::vector<Sent> sent;
  for (const RenderNodeFrame& node : nodes) {
    if (node.figures.has_value()) {
      sent.push_back({.node = &node, .figures = &*node.figures});
    }
  }
  return sent;
}

// The samples the devices of a frame dropped, and the device that dropped
// the most.
struct Drops {
  // The samples dropped, every device's summed.
  base::quantity::SampleTotal total;
  // The most samples one device dropped.
  base::quantity::SampleTotal most;
  // That device, as "render node 2 (render-02) cpu1".
  std::string where;

  // Adds the devices of the render node of `sent`.
  void Add(const Sent& sent) {
    for (const network::protocol::DeviceFigures& device :
         sent.figures->devices) {
      const base::quantity::SampleTotal dropped = DroppedBy(device);
      total += dropped;
      if (dropped > most) {
        most = dropped;
        where = std::format("{} {}", sent.node->Name(), device.name);
      }
    }
  }
};

// The summary line of the render node of `sent` whose figures `measure`
// reads largest, as "\n  <what>: <value>, <render node>". `format` writes
// the value. Empty when no render node sent figures.
template <typename Measure, typename Format>
std::string LargestOf(const std::vector<Sent>& sent, std::string_view what,
                      const Measure& measure, const Format& format) {
  const auto largest = std::ranges::max_element(
      sent, {}, [&](const Sent& one) { return measure(*one.figures); });
  if (largest == sent.end()) {
    return {};
  }
  return std::format("\n  {}: {}, {}", what, format(measure(*largest->figures)),
                     largest->node->Name());
}

// Whether `device` rendered a pass of the frame.
bool HasRendered(const network::protocol::DeviceFigures& device) {
  return std::ranges::any_of(
      device.products,
      [](const network::protocol::DeviceProductFigures& product) {
        return product.passes > base::quantity::PassCount();
      });
}

// The devices of `sent` that rendered a pass of the frame.
std::uint64_t DevicesThatRendered(const std::vector<Sent>& sent) {
  std::uint64_t devices = 0;
  for (const Sent& one : sent) {
    devices += static_cast<std::uint64_t>(
        std::ranges::count_if(one.figures->devices, HasRendered));
  }
  return devices;
}

// The summary line of the render nodes of `nodes` lost during the frame, as
// "\n  lost: <render node>, ...". Empty when none is lost.
std::string LostOf(const std::vector<RenderNodeFrame>& nodes) {
  std::string names;
  for (const RenderNodeFrame& node : nodes) {
    if (node.lost == RenderNodeFrame::Lost::kYes) {
      names += (names.empty() ? "" : ", ") + node.Name();
    }
  }
  return names.empty() ? names : "\n  lost: " + names;
}

// Returns the type of `file_system` when it is a mount, or null on a local
// disk.
Value MountTypeOf(const base::machine::FileSystem& file_system) {
  return file_system.kind == base::machine::FileSystemKind::kLocalDisk
             ? Value()
             : contract::metric::TextOrNull(file_system.type);
}

// Returns the name of a mount's kind in the report, "network" or "other",
// or null on a local disk.
Value MountKindOf(base::machine::FileSystemKind kind) {
  switch (kind) {
    case base::machine::FileSystemKind::kNetworkMount:
      return "network";
    case base::machine::FileSystemKind::kOtherMount:
      return "other";
    case base::machine::FileSystemKind::kLocalDisk:
      break;
  }
  return {};
}

// The members of the entry of `node` after the coordinator node's measures.
// They are the render node's own `figures`, with the load first when the
// figures hold it.
Object FiguresOf(const RenderNodeFigures& figures,
                 const RenderNodeFrame& node) {
  Array devices;
  devices.reserve(figures.devices.size());
  for (const network::protocol::DeviceFigures& device : figures.devices) {
    devices.push_back(DeviceOf(device, node));
  }
  Object members;
  if (figures.load.has_value()) {
    members.push_back(
        {.name = "load", .value = contract::metric::LoadOf(*figures.load)});
  }
  for (Member& member : Object{
           {.name = "seconds", .value = SecondsOf(figures.time)},
           {.name = "peak_rss_bytes", .value = figures.peak_rss_bytes},
           {.name = "sync", .value = contract::metric::SyncOf(figures.sync)},
           {.name = "commit_seconds", .value = SecondsOf(figures.commit)},
           {.name = "devices", .value = std::move(devices)},
           {.name = "film_wait_seconds", .value = SecondsOf(figures.film_wait)},
           {
               .name = "aside_wait_seconds",
               .value = SecondsOf(figures.aside_wait),
           },
           {.name = "system", .value = SystemOf(figures.system)},
           {
               .name = "scene_file_system",
               .value = MountTypeOf(figures.scene_file_system),
           },
           {
               .name = "scene_file_system_kind",
               .value = MountKindOf(figures.scene_file_system.kind),
           },
       }) {
    members.push_back(std::move(member));
  }
  return members;
}

}  // namespace

std::string RenderNodeFrame::Name() const {
  return std::format("render node {} ({})", number, host);
}

std::vector<contract::metric::Hint> ReportHints(const FrameReport& report) {
  std::vector<contract::metric::Hint> hints = contract::metric::HintsOf(
      CoordinatorNodeStatisticsOf(report),
      {
          .system = report.system,
          .load = std::nullopt,
          .scene_file_system = {},
          .product_file_systems = report.product_file_systems,
          .checkpoints = report.checkpoints,
          .checkpoint_file_system = report.checkpoint_file_system,
      });
  for (const RenderNodeFrame& node : report.render_nodes) {
    std::ranges::move(NodeHintsOf(node), std::back_inserter(hints));
    if (auto held = FilmIntervalHintOf(node, report.run_frames)) {
      hints.push_back(*std::move(held));
    }
  }
  if (auto too_few = contract::metric::TooFewPassesHint(SpreadOf(report))) {
    hints.push_back(*std::move(too_few));
  }
  return hints;
}

std::string SummaryLine(const FrameReport& report) {
  std::uint64_t passes = 0;
  std::uint64_t nodes = 0;
  for (const RenderNodeFrame& node : report.render_nodes) {
    passes += node.measures.passes.Value();
    nodes += node.measures.passes > base::quantity::PassTotal() ? 1 : 0;
  }
  const std::vector<Sent> sent = SentOf(report.render_nodes);
  const std::uint64_t devices = DevicesThatRendered(sent);
  const auto duration = [](contract::metric::PhaseTime time) {
    return FormatDuration(time);
  };
  return std::format(
      "{}: {} {} on {} {}{} in {}{}{}{}\n  coordinator node's peak RSS: {}{}",
      FrameNameOf(report), FormatCount(passes),
      Plural(passes, "pass", "passes"), FormatCount(nodes),
      Plural(nodes, "render node", "render nodes"),
      devices > 0 ? std::format(", {} {}", FormatCount(devices),
                                Plural(devices, "device", "devices"))
                  : std::string(),
      FormatDuration(report.render),
      LargestOf(
          sent, "slowest sync",
          [](const RenderNodeFigures& one) { return one.sync.time; }, duration),
      LargestOf(
          sent, "slowest commit",
          [](const RenderNodeFigures& one) { return one.commit; }, duration),
      LargestOf(
          sent, "peak RSS",
          [](const RenderNodeFigures& one) { return one.peak_rss_bytes; },
          [](base::quantity::Bytes size) { return std::format("{}", size); }),
      report.peak_rss_bytes, LostOf(report.render_nodes));
}

std::optional<std::string> DroppedSamplesWarning(const FrameReport& report) {
  Drops drops;
  for (const Sent& one : SentOf(report.render_nodes)) {
    drops.Add(one);
  }
  if (drops.total == base::quantity::SampleTotal()) {
    return std::nullopt;
  }
  return std::format("{}: {} {} dropped as NaN or infinite (most on {})",
                     FrameNameOf(report), FormatCount(drops.total),
                     Plural(drops.total, "sample", "samples"), drops.where);
}

Value RenderNodeOf(const RenderNodeFrame& node) {
  Object members = MeasuresOf(node);
  if (node.lost == RenderNodeFrame::Lost::kYes) {
    members.push_back({.name = "lost", .value = true});
    members.push_back({.name = "reason", .value = node.gone});
    return members;
  }
  if (!node.gone.empty()) {
    members.push_back({.name = "left", .value = node.gone});
  }
  if (node.figures.has_value()) {
    for (Member& member : FiguresOf(*node.figures, node)) {
      members.push_back(std::move(member));
    }
  }
  return members;
}

Object FrameLineOf(const FrameReport& report) {
  Object members{
      {
          .name = "frame",
          .value = contract::metric::TimeCodeOf(report.time_code),
      },
      {.name = "seconds", .value = SecondsOf(report.time)},
      {.name = "end_seconds", .value = SecondsOf(report.end)},
      {.name = "render_seconds", .value = SecondsOf(report.render)},
      {.name = "peak_rss_bytes", .value = report.peak_rss_bytes},
      {.name = "system", .value = SystemOf(report.system)},
      {
          .name = "products",
          .value = contract::metric::ArrayOf(report.products, ProductOf),
      },
      {
          .name = "checkpoints",
          .value = contract::metric::ArrayOf(report.checkpoints,
                                             contract::metric::CheckpointOf),
      },
      {
          .name = "render_nodes",
          .value = contract::metric::ArrayOf(report.render_nodes, RenderNodeOf),
      },
  };
  if (!report.hints.empty()) {
    members.push_back({
        .name = "hints",
        .value =
            contract::metric::ArrayOf(report.hints, contract::metric::HintOf),
    });
  }
  return members;
}

}  // namespace umbra::coordinator::run
