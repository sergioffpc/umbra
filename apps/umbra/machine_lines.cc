// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The machine's lines under a phase's line. What they show is in
// apps/umbra/machine_lines.h.
//
// For each resource of the IO line:
// 1. Skip it unless its bytes grew from the phase's first sample to the
//    newest.
// 2. Divide the growth of each counter, from the window's oldest sample to
//    its newest, by the time between them.
// 3. Write the rates that are not zero, after their arrows. Two rates of
//    the same unit share it: "↓150.0 ↑30.0 MB/s".
// 4. Add the share of the time blocked, when both samples hold it.

#include "machine_lines.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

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

// One IO resource of the line: its name and its counters in a sample.
struct Resource {
  // The name the user reads.
  std::string_view name;
  // The resource's counters in a sample.
  IoCounters MachineSample::* counters;
};

// The IO resources, in the order the line shows them.
constexpr std::array kResources = {
    Resource{
        .name = "block IO",
        .counters = &MachineSample::block_io,
    },
    Resource{
        .name = "network mounts",
        .counters = &MachineSample::network_mounts,
    },
    Resource{
        .name = "cluster link",
        .counters = &MachineSample::cluster_link,
    },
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

// Whether the resource's bytes grew from `older` to `newer`, either way.
bool HasTraffic(const IoCounters& older, const IoCounters& newer) {
  return Growth(older.in, newer.in) > core::Bytes(0) ||
         Growth(older.out, newer.out) > core::Bytes(0);
}

// A rate split into its number and its unit: "150.0" and "MB/s".
std::pair<std::string, std::string> SplitRate(double per_second) {
  const std::string rate = core::FormatRate(per_second, "B");
  const std::size_t space = rate.find(' ');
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

// The text of a resource whose counters are `older` and `newer`, `span`
// apart: its rates, and its share blocked when both samples hold it.
std::string ResourceText(std::string_view name, const IoCounters& older,
                         const IoCounters& newer,
                         std::chrono::duration<double> span) {
  const auto inward = static_cast<double>(Growth(older.in, newer.in).Value());
  const auto outward =
      static_cast<double>(Growth(older.out, newer.out).Value());
  std::string text = std::format(
      "{} {}", name, Rates(inward / span.count(), outward / span.count()));
  if (older.blocked.has_value() && newer.blocked.has_value()) {
    const std::chrono::duration<double> blocked =
        std::max(*newer.blocked - *older.blocked, std::chrono::microseconds(0));
    const double percent =
        std::min(kPercent, std::round(kPercent * (blocked / span)));
    text += std::format(", {:.0f}% blocked", percent);
  }
  return text;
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

std::string IoLine(const SampleWindow& window) {
  const MachineSample& older = window.oldest();
  const MachineSample& newer = window.newest();
  const std::chrono::duration<double> span = newer.time - older.time;
  if (span.count() <= 0.0) {
    return {};
  }
  std::string line;
  for (const Resource& resource : kResources) {
    if (!HasTraffic(window.first().*resource.counters,
                    newer.*resource.counters)) {
      continue;
    }
    if (!line.empty()) {
      line += kSeparator;
    }
    line += ResourceText(resource.name, older.*resource.counters,
                         newer.*resource.counters, span);
  }
  return line;
}

}  // namespace umbra::diagnostics
