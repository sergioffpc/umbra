// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The machine's lines under a phase's line. What they show is in
// apps/umbra/machine_lines.h.
//
// For the CPU and memory line:
// 1. Divide the growth of each time counter, from the window's oldest
//    sample to its newest, by the time between them: by that time times
//    the CPUs umbra may use, for busy.
// 2. Divide the memory held by its limit, in the newest sample.
// 3. Write each share whose counters both samples hold, capped at 100%.
//
// For each resource of the IO line:
// 1. Take the growth of its sources' counters from the window's oldest
//    sample to its newest. The disk has one source. The network has two,
//    the mounts and umbra's connections: their bytes add up, and the
//    larger of their shares blocked stands for both.
// 2. Skip the resource unless its bytes grew from the phase's first sample
//    to the newest.
// 3. Divide the bytes by the time between the window's samples. Write the
//    rates that are not zero, after their arrows. Two rates of the same
//    unit share it: "↓150.0 ↑30.0 MB/s".
// 4. Add the share of the time blocked, when a source holds it in both
//    samples.

#include "machine_lines.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/core/machine_sample.h"
#include "umbra/core/number_format.h"
#include "umbra/core/quantity.h"

namespace umbra::diagnostics {
namespace {

using core::IoCounters;
using core::MachineSample;

// The span of the rates: the last second.
constexpr std::chrono::seconds kWindow{1};
// The percentage of the whole wall time.
constexpr double kPercent = 100.0;
// What separates two resources on a line.
constexpr std::string_view kSeparator = " · ";

// What crossed a resource between two samples.
struct Flow {
  // What came in.
  core::Bytes in{0};
  // What went out.
  core::Bytes out{0};
  // The share of the time spent blocked, from 0 to 1 or more. None when no
  // source holds it.
  std::optional<double> blocked;
};

// The growth of a counter from `older` to `newer`. It is 0 when either
// lacks the counter, or when the counter fell.
core::Bytes Growth(const std::optional<core::Bytes>& older,
                   const std::optional<core::Bytes>& newer) {
  if (!older.has_value() || !newer.has_value() || *newer < *older) {
    return core::Bytes(0);
  }
  return *newer - *older;
}

// What crossed a source whose counters are `older` and `newer`, `span`
// apart.
Flow FlowOf(const IoCounters& older, const IoCounters& newer,
            std::chrono::duration<double> span) {
  Flow flow{
      .in = Growth(older.in, newer.in),
      .out = Growth(older.out, newer.out),
      .blocked = std::nullopt,
  };
  if (older.blocked.has_value() && newer.blocked.has_value()) {
    const std::chrono::duration<double> blocked =
        std::max(*newer.blocked - *older.blocked, std::chrono::microseconds(0));
    flow.blocked = blocked / span;
  }
  return flow;
}

// The flow of two sources of one resource: their bytes add up, and the
// larger share blocked stands for both, since the two may overlap.
Flow Combined(const Flow& first, const Flow& second) {
  Flow flow{
      .in = first.in + second.in,
      .out = first.out + second.out,
      .blocked = first.blocked.has_value() ? first.blocked : second.blocked,
  };
  if (first.blocked.has_value() && second.blocked.has_value()) {
    flow.blocked = std::max(*first.blocked, *second.blocked);
  }
  return flow;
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
};

// The IO resources, in the order the line shows them.
constexpr std::array kResources = {
    Resource{.name = "disk", .flow = &DiskFlow},
    Resource{.name = "network", .flow = &NetworkFlow},
};

// A rate split into its number and its unit: "150.0" and "MB/s".
std::pair<std::string, std::string> SplitRate(double per_second) {
  const std::string rate = core::FormatRate(per_second, "B");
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
  return core::FormatRate(0.0, "B");
}

// The text of a resource named `name` whose flow over `span` is `flow`:
// its rates, and its share blocked when a source holds it.
std::string ResourceText(std::string_view name, const Flow& flow,
                         std::chrono::duration<double> span) {
  std::string text =
      std::format("{} {}", name,
                  Rates(static_cast<double>(flow.in.Value()) / span.count(),
                        static_cast<double>(flow.out.Value()) / span.count()));
  if (flow.blocked.has_value()) {
    const double percent =
        std::min(kPercent, std::round(kPercent * *flow.blocked));
    text += std::format(", {:.0f}% blocked", percent);
  }
  return text;
}

// The share of `span` that a time counter grew by from `older` to
// `newer`, as a percentage of `span` times `cpus`. None when either sample
// lacks the counter, or the window holds one sample.
std::optional<double> TimeShare(
    const std::optional<std::chrono::microseconds>& older,
    const std::optional<std::chrono::microseconds>& newer,
    std::chrono::duration<double> span, double cpus) {
  if (!older.has_value() || !newer.has_value() || span.count() <= 0.0 ||
      cpus <= 0.0) {
    return std::nullopt;
  }
  const std::chrono::duration<double> grown =
      std::max(*newer - *older, std::chrono::microseconds(0));
  return std::min(kPercent, std::round(kPercent * (grown / span) / cpus));
}

// Adds "<share>% <word>" to `parts` when there is a share.
void AddShare(std::vector<std::string>& parts, std::optional<double> share,
              std::string_view word) {
  if (share.has_value()) {
    parts.push_back(std::format("{:.0f}% {}", *share, word));
  }
}

// `name`, then `parts` joined by commas: "cpu 94% busy, 12% throttled".
// Empty without parts.
std::string JoinedAfter(std::string_view name,
                        std::span<const std::string> parts) {
  if (parts.empty()) {
    return {};
  }
  std::string text(name);
  for (std::size_t part = 0; part < parts.size(); ++part) {
    text += std::format("{}{}", part == 0 ? " " : ", ",
                        parts.subspan(part).front());
  }
  return text;
}

// The CPU's part of the line, between `older` and `newer`.
std::string CpuText(const core::CpuCounters& older,
                    const core::CpuCounters& newer,
                    std::chrono::duration<double> span) {
  std::vector<std::string> parts;
  if (newer.cpus.has_value()) {
    AddShare(parts, TimeShare(older.usage, newer.usage, span, *newer.cpus),
             "busy");
  }
  AddShare(parts, TimeShare(older.throttled, newer.throttled, span, 1.0),
           "throttled");
  AddShare(parts, TimeShare(older.pressure, newer.pressure, span, 1.0),
           "pressure");
  return JoinedAfter("cpu", parts);
}

// The memory's part of the line, between `older` and `newer`: its share of
// its limit now, then the share of the time stalled.
std::string MemoryText(const core::MemoryCounters& older,
                       const core::MemoryCounters& newer,
                       std::chrono::duration<double> span) {
  std::vector<std::string> parts;
  if (newer.held.has_value() && newer.limit.has_value() &&
      newer.limit->Value() > 0) {
    const double held = kPercent * static_cast<double>(newer.held->Value()) /
                        static_cast<double>(newer.limit->Value());
    parts.push_back(
        std::format("{:.0f}%", std::min(kPercent, std::round(held))));
  }
  AddShare(parts, TimeShare(older.stalled, newer.stalled, span, 1.0),
           "stalled");
  return JoinedAfter("ram", parts);
}

}  // namespace

SampleWindow::SampleWindow(const MachineSample& first)
    : first_(first), samples_{first} {}

void SampleWindow::Add(const MachineSample& sample) {
  samples_.push_back(sample);
  // The second sample replaces the oldest while it is a second older than
  // the newest too.
  while (samples_.size() > 2 &&
         std::next(samples_.begin())->time <= sample.time - kWindow) {
    samples_.pop_front();
  }
}

std::string CpuMemoryLine(const SampleWindow& window) {
  const MachineSample& older = window.oldest();
  const MachineSample& newer = window.newest();
  const std::chrono::duration<double> span = newer.time - older.time;
  std::string line = CpuText(older.cpu, newer.cpu, span);
  const std::string memory = MemoryText(older.memory, newer.memory, span);
  if (!line.empty() && !memory.empty()) {
    line += kSeparator;
  }
  return line + memory;
}

std::string IoLine(const SampleWindow& window) {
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
    if (since_begin.in == core::Bytes(0) && since_begin.out == core::Bytes(0)) {
      continue;
    }
    if (!line.empty()) {
      line += kSeparator;
    }
    line +=
        ResourceText(resource.name, resource.flow(older, newer, span), span);
  }
  return line;
}

}  // namespace umbra::diagnostics
