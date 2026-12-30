// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the machine's lines are computed. What they show is in
// apps/umbra/machine_lines.h.
//
// The CPU and memory line:
// 1. Take how much each time counter grew from the window's oldest sample to
//    its newest.
// 2. Divide it by the time between the two samples. For busy, divide by that
//    time times the CPUs that umbra may use: 4 CPUs have 4 s to give in each
//    second.
// 3. Divide the memory held by its limit, both of the newest sample.
//
// The GPU line:
// 1. Take the GPU devices of the newest sample whose host is the sample's.
// 2. For each share, take the mean over the GPUs that have it.
// 3. Sum the VRAM in use and the VRAM there is, over the GPUs that have both,
//    and divide.
//
// The IO line, for each resource:
// 1. Leave the resource out unless something grew since the phase's first
//    sample: its bytes, its sampled time, or that of a render node of this
//    machine. A render node that was first heard later counts from its first
//    heartbeat.
// 2. Take how much each source grew from the window's oldest sample to its
//    newest. The disk has one source. The network has two, the file servers and
//    umbra's connections, and their bytes add up.
// 3. Divide the bytes by the time between the samples, for the rates. Two rates
//    with the same unit share it: "↓150.0 ↑30.0 MB/s".
// 4. Take the largest share blocked: by each source's counter, by its sampled
//    time, and by the render nodes of this machine (apps/umbra/node_shares.h).
//    Without any of them, write no share.
//
// The device lines:
// 1. Sort the devices by the render node's name and number, then by their own
//    name.
// 2. Make a row of figures from each device.
// 3. With more than kMostDeviceLines rows, keep the 7 that waited most, and
//    count the others in a last line.
// 4. Pad the names to the same width, so that the figures line up.

#include "machine_lines.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "figure_marks.h"
#include "node_shares.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/machine/machine_sample.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::diagnostics {
namespace {

using base::machine::IoCounters;
using base::machine::MachineSample;
using base::quantity::Fraction;
using base::quantity::RoundToHundredths;

// The span of the rates: the last second.
constexpr std::chrono::seconds kWindow{1};
// What separates two resources on a line.
constexpr std::string_view kSeparator = " · ";

// The share of memory that `part` is of `whole`.
Fraction ShareOf(base::quantity::Bytes part, base::quantity::Bytes whole) {
  return base::quantity::ShareOf(part.Value(), whole.Value());
}

// What crossed a resource between two samples.
struct Flow {
  // What came in.
  base::quantity::Bytes in{0};
  // What went out.
  base::quantity::Bytes out{0};
  // The share of the time spent blocked, in whole hundredths. None when no
  // source holds it.
  std::optional<Fraction> blocked;
  // The time the wait sampler caught a thread waiting on the resource.
  std::chrono::microseconds sampled{0};
};

// The growth of a counter of bytes from `older` to `newer`. It is 0 when either
// lacks the counter, or when `newer` is smaller.
base::quantity::Bytes Growth(
    const std::optional<base::quantity::Bytes>& older,
    const std::optional<base::quantity::Bytes>& newer) {
  if (!older.has_value() || !newer.has_value() || *newer < *older) {
    return base::quantity::Bytes(0);
  }
  return *newer - *older;
}

// The growth of a time counter from `older` to `newer`. None when either
// lacks the counter. It is 0 when `newer` is smaller.
std::optional<std::chrono::microseconds> Growth(
    const std::optional<std::chrono::microseconds>& older,
    const std::optional<std::chrono::microseconds>& newer) {
  if (!older.has_value() || !newer.has_value()) {
    return std::nullopt;
  }
  return std::max(*newer - *older, std::chrono::microseconds(0));
}

// The larger of two shares of the same time, or the only one there is. The
// waits that they measure may overlap, so their sum would mean nothing.
std::optional<Fraction> Larger(std::optional<Fraction> first,
                               std::optional<Fraction> second) {
  if (!first.has_value() || !second.has_value()) {
    return first.has_value() ? first : second;
  }
  return std::max(*first, *second);
}

// The share of `span` that `time` is, in whole hundredths, or none
// without a time.
std::optional<Fraction> ShareOf(std::optional<std::chrono::microseconds> time,
                                std::chrono::duration<double> span) {
  if (!time.has_value()) {
    return std::nullopt;
  }
  return RoundToHundredths(base::quantity::ShareOf(
      std::chrono::duration<double>(*time).count(), span.count()));
}

// What crossed a source whose counters are `older` and `newer`, `span`
// apart. Its share blocked is the larger of its counter's and its sampled
// one. The sampler sees only the waits on FUSE and virtiofs mounts. So a
// sampled time of zero gives no share: "0% blocked" would say that nothing
// waited, and on a local disk the sampler does not know.
Flow FlowOf(const IoCounters& older, const IoCounters& newer,
            std::chrono::duration<double> span) {
  const std::chrono::microseconds sampled =
      Growth(older.sampled_blocked, newer.sampled_blocked)
          .value_or(std::chrono::microseconds(0));
  return {
      .in = Growth(older.in, newer.in),
      .out = Growth(older.out, newer.out),
      .blocked =
          Larger(ShareOf(Growth(older.blocked, newer.blocked), span),
                 sampled.count() > 0 ? ShareOf(std::optional(sampled), span)
                                     : std::nullopt),
      .sampled = sampled,
  };
}

// The flow of two sources of one resource: their bytes add up, and the
// larger share blocked stands for both.
Flow Combined(const Flow& first, const Flow& second) {
  return {
      .in = first.in + second.in,
      .out = first.out + second.out,
      .blocked = Larger(first.blocked, second.blocked),
      .sampled = first.sampled + second.sampled,
  };
}

// The disk's flow between `older` and `newer`.
Flow DiskFlow(const MachineSample& older, const MachineSample& newer,
              std::chrono::duration<double> span) {
  return FlowOf(older.disk, newer.disk, span);
}

// The network's flow between `older` and `newer`: the mounts and umbra's
// connections.
Flow NetworkFlow(const MachineSample& older, const MachineSample& newer,
                 std::chrono::duration<double> span) {
  return Combined(FlowOf(older.network_mounts, newer.network_mounts, span),
                  FlowOf(older.cluster_link, newer.cluster_link, span));
}

// One IO resource of the line: its name and how its flow is read.
struct Resource {
  // The name the user reads.
  std::string_view name;
  // Reads the resource's flow between two samples.
  Flow (*flow)(const MachineSample&, const MachineSample&,
               std::chrono::duration<double>);
  // The time a render node's sampler caught on the resource.
  NodeTime node_time;
};

// The IO resources, in the order the line shows them.
constexpr std::array kResources = {
    Resource{
        .name = "disk",
        .flow = &DiskFlow,
        .node_time = &base::machine::NodeWaits::disk,
    },
    Resource{
        .name = "network",
        .flow = &NetworkFlow,
        .node_time = &base::machine::NodeWaits::network,
    },
};

// A rate split into its number and its unit: "150.0" and "MB/s".
std::pair<std::string, std::string> SplitRate(double per_second) {
  const std::string rate = base::diagnostic::FormatRate(per_second, "B");
  const std::size_t space = rate.find(' ');
  if (space == std::string::npos) {
    return {rate, {}};
  }
  return {rate.substr(0, space), rate.substr(space + 1)};
}

// The rates in and out, in bytes per second, each left out when it is
// zero: "↓150.0 ↑30.0 MB/s", "↓1.1 GB/s ↑4.0 MB/s", "0.0 B/s".
std::string Rates(double inward, double outward) {
  const auto [in_number, in_unit] = SplitRate(inward);
  const auto [out_number, out_unit] = SplitRate(outward);
  if (inward > 0.0 && outward > 0.0) {
    return in_unit == out_unit
               ? std::format("↓{} ↑{} {}", in_number, out_number, out_unit)
               : std::format("↓{} {} ↑{} {}", in_number, in_unit, out_number,
                             out_unit);
  }
  if (inward > 0.0) {
    return std::format("↓{} {}", in_number, in_unit);
  }
  if (outward > 0.0) {
    return std::format("↑{} {}", out_number, out_unit);
  }
  return base::diagnostic::FormatRate(0.0, "B");
}

// "<share>% <word>", marked by `marks` as the figure of waiting
// "<resource> <word>".
std::string WaitingText(FigureMarks& marks, std::string_view resource,
                        Fraction share, std::string_view word) {
  return marks.MarkWaiting(std::format("{} {}", resource, word), share,
                           std::format("{:.0} {}", share, word));
}

// The text of a resource named `name` whose flow over `span` is `flow`:
// its rates, and its share blocked when a source holds it, marked by
// `marks`.
std::string ResourceText(std::string_view name, const Flow& flow,
                         std::chrono::duration<double> span,
                         FigureMarks& marks) {
  std::string text =
      std::format("{} {}", name,
                  Rates(static_cast<double>(flow.in.Value()) / span.count(),
                        static_cast<double>(flow.out.Value()) / span.count()));
  if (flow.blocked.has_value()) {
    text += ", " + WaitingText(marks, name, *flow.blocked, "blocked");
  }
  return text;
}

// How much a time counter grew from `older` to `newer`, as a share of `span`
// times `cpus`, in whole hundredths. `cpus` is 1 for a counter of the clock's
// time. None when either sample lacks the counter, or when `span` is zero,
// since the window holds one sample.
std::optional<Fraction> TimeShare(
    const std::optional<std::chrono::microseconds>& older,
    const std::optional<std::chrono::microseconds>& newer,
    std::chrono::duration<double> span, double cpus) {
  if (!older.has_value() || !newer.has_value() || span.count() <= 0.0 ||
      cpus <= 0.0) {
    return std::nullopt;
  }
  const std::chrono::duration<double> grown =
      std::max(*newer - *older, std::chrono::microseconds(0));
  return RoundToHundredths(base::quantity::ShareOf(grown / span, cpus));
}

// The share of the CPU quota's periods from `older` to `newer` in which the
// quota stopped the cgroup, in whole hundredths. None when either sample lacks
// the periods, or when `span` is zero, since the window holds one sample.
std::optional<Fraction> PeriodShare(
    const std::optional<base::machine::QuotaPeriods>& older,
    const std::optional<base::machine::QuotaPeriods>& newer,
    std::chrono::duration<double> span) {
  if (span.count() <= 0.0) {
    return std::nullopt;
  }
  return base::machine::GrowthOf(older, newer)
      .transform([](const base::machine::QuotaPeriods& grown) {
        return RoundToHundredths(base::machine::ThrottledShare(grown));
      });
}

// Adds "<share>% <word>" to `parts` when there is a share.
void AddShare(std::vector<std::string>& parts, std::optional<Fraction> share,
              std::string_view word) {
  if (share.has_value()) {
    parts.push_back(std::format("{:.0} {}", *share, word));
  }
}

// Adds the text of the figure of waiting "<resource> <word>" to `parts`,
// when there is a share.
void AddWaitingShare(std::vector<std::string>& parts, FigureMarks& marks,
                     std::string_view resource, std::optional<Fraction> share,
                     std::string_view word) {
  if (share.has_value()) {
    parts.push_back(WaitingText(marks, resource, *share, word));
  }
}

// `parts` joined by commas: "94% busy, 12% throttled".
std::string Joined(std::span<const std::string> parts) {
  std::string text;
  for (const std::string& part : parts) {
    text += text.empty() ? part : ", " + part;
  }
  return text;
}

// `name`, then `parts` joined by commas: "cpu 94% busy, 12% throttled".
// Empty without parts.
std::string JoinedAfter(std::string_view name,
                        std::span<const std::string> parts) {
  return parts.empty() ? std::string()
                       : std::format("{} {}", name, Joined(parts));
}

// The CPU's part of the line, between `older` and `newer`, its figures of
// waiting marked by `marks`.
std::string CpuText(const base::machine::CpuCounters& older,
                    const base::machine::CpuCounters& newer,
                    std::chrono::duration<double> span, FigureMarks& marks) {
  std::vector<std::string> parts;
  if (newer.cpus.has_value()) {
    AddShare(parts, TimeShare(older.usage, newer.usage, span, *newer.cpus),
             "busy");
  }
  AddWaitingShare(parts, marks, "cpu",
                  PeriodShare(older.quota_periods, newer.quota_periods, span),
                  "throttled");
  AddWaitingShare(parts, marks, "cpu",
                  TimeShare(older.pressure, newer.pressure, span, 1.0),
                  "pressure");
  return JoinedAfter("cpu", parts);
}

// The memory's part of the line, between `older` and `newer`: its share of
// its limit now, then the share of the time stalled, marked by `marks`.
std::string MemoryText(const base::machine::MemoryCounters& older,
                       const base::machine::MemoryCounters& newer,
                       std::chrono::duration<double> span, FigureMarks& marks) {
  std::vector<std::string> parts;
  if (newer.held.has_value() && newer.limit.has_value() &&
      *newer.limit > base::quantity::Bytes()) {
    parts.push_back(std::format("{:.0}", ShareOf(*newer.held, *newer.limit)));
  }
  AddWaitingShare(parts, marks, "ram",
                  TimeShare(older.stalled, newer.stalled, span, 1.0),
                  "stalled");
  return JoinedAfter("ram", parts);
}

// The figures of the GPU devices of `sample`'s host.
std::vector<base::machine::LiveFigures> MachineGpus(
    const MachineSample& sample) {
  std::vector<base::machine::LiveFigures> gpus;
  for (const base::machine::LiveDevice& device : sample.devices) {
    if (device.node == sample.host &&
        device.named.memory == base::machine::DeviceMemory::kVram) {
      gpus.push_back(device.named.figures);
    }
  }
  return gpus;
}

// The mean of the share that `figure` picks over the `gpus` that hold it,
// in whole hundredths, or none when no GPU holds it.
std::optional<Fraction> MeanShare(
    std::span<const base::machine::LiveFigures> gpus,
    std::optional<Fraction> base::machine::LiveFigures::* figure) {
  double sum = 0.0;
  std::size_t count = 0;
  for (const base::machine::LiveFigures& gpu : gpus) {
    if (const std::optional<Fraction>& share = gpu.*figure; share.has_value()) {
      sum += static_cast<double>(share->Value());
      ++count;
    }
  }
  if (count == 0) {
    return std::nullopt;
  }
  return RoundToHundredths(
      base::quantity::ShareOf(sum, static_cast<double>(count)));
}

// "vram N%": the VRAM in use over the VRAM there is, both summed over the
// `gpus` that hold them. Empty when none does.
std::string VramText(std::span<const base::machine::LiveFigures> gpus) {
  base::quantity::Bytes used;
  base::quantity::Bytes total;
  for (const base::machine::LiveFigures& gpu : gpus) {
    if (gpu.memory_used.has_value() && gpu.memory_total.has_value()) {
      used += *gpu.memory_used;
      total += *gpu.memory_total;
    }
  }
  if (total == base::quantity::Bytes()) {
    return {};
  }
  return std::format("vram {:.0}", ShareOf(used, total));
}

// The digits that `text` begins with, maybe none.
std::string_view LeadingDigits(std::string_view text) {
  return text.substr(
      0, std::min(text.size(), text.find_first_not_of("0123456789")));
}

// A number's digits without its leading zeros.
std::string_view WithoutLeadingZeros(std::string_view digits) {
  return digits.substr(std::min(digits.size(), digits.find_first_not_of('0')));
}

// Compares the next part of `first` and `second`, and takes it off both:
// a number, by value, when both begin with one, or else one character.
std::strong_ordering CompareNextPart(std::string_view& first,
                                     std::string_view& second) {
  const std::string_view first_digits = LeadingDigits(first);
  const std::string_view second_digits = LeadingDigits(second);
  if (!first_digits.empty() && !second_digits.empty()) {
    first.remove_prefix(first_digits.size());
    second.remove_prefix(second_digits.size());
    const std::string_view first_value = WithoutLeadingZeros(first_digits);
    const std::string_view second_value = WithoutLeadingZeros(second_digits);
    if (first_value.size() != second_value.size()) {
      return first_value.size() <=> second_value.size();
    }
    return first_value <=> second_value;
  }
  const char first_character = first.front();
  const char second_character = second.front();
  first.remove_prefix(1);
  second.remove_prefix(1);
  return first_character <=> second_character;
}

// Whether `name` goes before `other` in natural order. Natural order holds
// "render-01" and "render-1" equal, since both numbers are 1. Such names go by
// their characters, so that two render nodes never mix.
bool IsNameBefore(std::string_view name, std::string_view other) {
  const bool is_before = IsNaturallyBefore(name, other);
  const bool is_after = IsNaturallyBefore(other, name);
  return is_before || is_after ? is_before : name < other;
}

// Whether `first` goes before `second` on the device lines: by render
// node's name, then number, then by device name.
bool IsShownBefore(const base::machine::LiveDevice& first,
                   const base::machine::LiveDevice& second) {
  if (first.node != second.node) {
    return IsNameBefore(first.node.Text(), second.node.Text());
  }
  if (first.render_node != second.render_node) {
    return first.render_node < second.render_node;
  }
  return IsNameBefore(first.named.device, second.named.device);
}

// How the device lines name the render node of `device`: its host name,
// and its number too when another render node on `board` has that name.
std::string NodeLabel(const base::machine::LiveDevice& device,
                      std::span<const base::machine::LiveDevice> board) {
  const bool has_twin = std::ranges::any_of(
      board, [&device](const base::machine::LiveDevice& other) {
        return other.node == device.node &&
               other.render_node != device.render_node;
      });
  return has_twin ? std::format("{}#{}", device.node, device.render_node)
                  : std::format("{}", device.node);
}

// The share of the time between `device`'s last two heartbeats that it
// waited, in whole hundredths. None at its first heartbeat, or when either
// heartbeat lacks its time waited.
std::optional<Fraction> WaitingShare(const base::machine::LiveDevice& device) {
  if (!device.before.has_value() || !device.before->waited.has_value() ||
      !device.named.figures.waited.has_value() ||
      device.heard <= device.before->heard) {
    return std::nullopt;
  }
  const std::chrono::duration<double> waited =
      std::max(*device.named.figures.waited - *device.before->waited,
               std::chrono::nanoseconds(0));
  const std::chrono::duration<double> span =
      device.heard - device.before->heard;
  return RoundToHundredths(
      base::quantity::ShareOf(waited.count(), span.count()));
}

// "ram N%" or "vram N%", or empty without both memory figures.
std::string MemoryShare(const base::machine::NamedFigures& named) {
  const base::machine::LiveFigures& figures = named.figures;
  if (!figures.memory_used.has_value() || !figures.memory_total.has_value() ||
      *figures.memory_total == base::quantity::Bytes()) {
    return {};
  }
  return std::format(
      "{} {:.0}",
      named.memory == base::machine::DeviceMemory::kVram ? "vram" : "ram",
      ShareOf(*figures.memory_used, *figures.memory_total));
}

// "throttled: thermal" or "throttled: power", or empty when the clocks are
// not slowed down, or nothing says.
std::string_view ThrottledText(
    std::optional<base::machine::Slowdown> slowdown) {
  switch (slowdown.value_or(base::machine::Slowdown::kNone)) {
    case base::machine::Slowdown::kThermal:
      return "throttled: thermal";
    case base::machine::Slowdown::kPower:
      return "throttled: power";
    case base::machine::Slowdown::kNone:
      break;
  }
  return {};
}

// One device's line, before its label is padded and its figures are
// marked.
struct DeviceRow {
  // The render node's label and the device's name.
  std::string label;
  // The key of the device's share waited, for its mark.
  std::string key;
  // The share waited, when there is one.
  std::optional<Fraction> waiting;
  // "ram N%" or "vram N%", or empty.
  std::string memory;
  // "throttled: <reason>", or empty.
  std::string_view throttled;
};

// The row of `device`, among the devices of `board`.
DeviceRow RowOf(const base::machine::LiveDevice& device,
                std::span<const base::machine::LiveDevice> board) {
  return {
      .label =
          std::format("{} {}", NodeLabel(device, board), device.named.device),
      .key = std::format("{}#{} {} waiting", device.node, device.render_node,
                         device.named.device),
      .waiting = WaitingShare(device),
      .memory = MemoryShare(device.named),
      .throttled = ThrottledText(device.named.figures.slowdown),
  };
}

// The figures of `row`, joined by commas, marked by `marks`. Spaces before the
// share waited make it as wide as "100%", and are not part of the mark.
std::string FiguresOf(const DeviceRow& row, FigureMarks& marks) {
  std::vector<std::string> parts;
  if (row.waiting.has_value()) {
    const std::string percentage = std::format("{:.0}", *row.waiting);
    constexpr std::size_t kWidth = 4;
    parts.push_back(
        std::string(kWidth - std::min(kWidth, percentage.size()), ' ') +
        marks.MarkWaiting(row.key, *row.waiting,
                          std::format("{} waiting", percentage)));
  }
  if (!row.memory.empty()) {
    parts.push_back(row.memory);
  }
  if (!row.throttled.empty()) {
    parts.push_back(Marked(row.throttled));
  }
  return Joined(parts);
}

// The rows of the devices of `board`, in the order the lines show them.
std::vector<DeviceRow> SortedRows(
    std::span<const base::machine::LiveDevice> board) {
  std::vector<const base::machine::LiveDevice*> devices;
  devices.reserve(board.size());
  for (const base::machine::LiveDevice& device : board) {
    devices.push_back(&device);
  }
  std::ranges::sort(devices, [](const auto* first, const auto* second) {
    return IsShownBefore(*first, *second);
  });
  std::vector<DeviceRow> rows;
  rows.reserve(devices.size());
  for (const base::machine::LiveDevice* const device : devices) {
    rows.push_back(RowOf(*device, board));
  }
  return rows;
}

// The line that counts the `left` devices not shown, with the largest
// share waited among them, `most_left`, marked by `marks`.
std::string RestLine(std::size_t left, std::optional<Fraction> most_left,
                     FigureMarks& marks) {
  if (!most_left.has_value()) {
    return std::format("… {} more devices", left);
  }
  return std::format("… {} more devices, at most {}", left,
                     WaitingText(marks, "more devices", *most_left, "waiting"));
}

// Keeps the 7 of `rows` that waited most, in the order they had, and drops the
// others. A row without a share counts as having waited least. Gives the line
// that counts the dropped rows, its share waited marked by `marks`.
std::string KeepThoseThatWaitedMost(std::vector<DeviceRow>& rows,
                                    FigureMarks& marks) {
  constexpr std::size_t kKept = kMostDeviceLines - 1;
  std::vector<std::size_t> by_wait(rows.size());
  std::ranges::iota(by_wait, std::size_t{0});
  std::ranges::stable_sort(
      by_wait, std::ranges::greater(),
      [&rows](std::size_t row) { return rows.at(row).waiting; });
  std::vector<bool> kept(rows.size());
  std::optional<Fraction> most_left;
  for (std::size_t rank = 0; rank < by_wait.size(); ++rank) {
    const std::size_t row = by_wait.at(rank);
    if (rank < kKept) {
      kept.at(row) = true;
    } else if (const std::optional<Fraction> waiting = rows.at(row).waiting;
               waiting.has_value()) {
      most_left = std::max(most_left.value_or(Fraction()), *waiting);
    }
  }
  std::vector<DeviceRow> shown;
  for (std::size_t row = 0; row < rows.size(); ++row) {
    if (kept.at(row)) {
      shown.push_back(std::move(rows.at(row)));
    }
  }
  const std::size_t left = rows.size() - shown.size();
  rows = std::move(shown);
  return RestLine(left, most_left, marks);
}

}  // namespace

SampleWindow::SampleWindow(const MachineSample& first)
    : first_(first), samples_{first} {}

void SampleWindow::Add(const MachineSample& sample) {
  samples_.push_back(sample);
  // While the second sample is a second older than the newest too, the first
  // is not needed.
  while (samples_.size() > 2 &&
         std::next(samples_.begin())->time <= sample.time - kWindow) {
    samples_.pop_front();
  }
}

std::string CpuMemoryLine(const SampleWindow& window, FigureMarks& marks) {
  const MachineSample& older = window.oldest();
  const MachineSample& newer = window.newest();
  const std::chrono::duration<double> span = newer.time - older.time;
  std::string line = CpuText(older.cpu, newer.cpu, span, marks);
  const std::string memory =
      MemoryText(older.memory, newer.memory, span, marks);
  if (!line.empty() && !memory.empty()) {
    line += kSeparator;
  }
  return line + memory;
}

std::string GpuLine(const SampleWindow& window, FigureMarks& marks) {
  const std::vector<base::machine::LiveFigures> gpus =
      MachineGpus(window.newest());
  std::vector<std::string> parts;
  AddShare(parts, MeanShare(gpus, &base::machine::LiveFigures::busy), "busy");
  AddWaitingShare(parts, marks, "gpu",
                  MeanShare(gpus, &base::machine::LiveFigures::throttled),
                  "throttled");
  AddWaitingShare(parts, marks, "gpu",
                  MeanShare(gpus, &base::machine::LiveFigures::others),
                  "others");
  std::string line = JoinedAfter("gpu", parts);
  const std::string vram = VramText(gpus);
  if (!line.empty() && !vram.empty()) {
    line += kSeparator;
  }
  return line + vram;
}

std::string IoLine(const SampleWindow& window, FigureMarks& marks) {
  const MachineSample& older = window.oldest();
  const MachineSample& newer = window.newest();
  const std::chrono::duration<double> span = newer.time - older.time;
  if (span.count() <= 0.0) {
    return {};
  }
  const std::chrono::duration<double> phase = newer.time - window.first().time;
  std::string line;
  for (const Resource& resource : kResources) {
    const Flow since_begin = resource.flow(window.first(), newer, phase);
    if (since_begin.in == base::quantity::Bytes(0) &&
        since_begin.out == base::quantity::Bytes(0) &&
        since_begin.sampled == std::chrono::microseconds(0) &&
        !HasNodeWaitedSince(window.first(), newer, resource.node_time)) {
      continue;
    }
    if (!line.empty()) {
      line += kSeparator;
    }
    Flow flow = resource.flow(older, newer, span);
    flow.blocked = Larger(flow.blocked, NodesShare(newer, resource.node_time));
    line += ResourceText(resource.name, flow, span, marks);
  }
  return line;
}

bool IsNaturallyBefore(std::string_view first, std::string_view second) {
  while (!first.empty() && !second.empty()) {
    if (const std::strong_ordering order = CompareNextPart(first, second);
        order != std::strong_ordering::equal) {
      return order == std::strong_ordering::less;
    }
  }
  return first.empty() && !second.empty();
}

std::vector<std::string> DeviceLines(const SampleWindow& window,
                                     FigureMarks& marks) {
  std::vector<DeviceRow> rows = SortedRows(window.newest().devices);
  if (rows.empty()) {
    return {};
  }
  const std::string rest = rows.size() > kMostDeviceLines
                               ? KeepThoseThatWaitedMost(rows, marks)
                               : std::string();
  const std::size_t width =
      std::ranges::max(rows, {}, [](const DeviceRow& row) {
        return row.label.size();
      }).label.size();
  std::vector<std::string> lines;
  lines.reserve(rows.size() + 1);
  for (const DeviceRow& row : rows) {
    const std::string figures = FiguresOf(row, marks);
    lines.push_back(figures.empty()
                        ? row.label
                        : std::format("{:<{}} {}", row.label, width, figures));
  }
  if (!rest.empty()) {
    lines.push_back(rest);
  }
  return lines;
}

}  // namespace umbra::diagnostics
