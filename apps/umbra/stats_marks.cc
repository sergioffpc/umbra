// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` decides that a figure is marked. The rules are in
// apps/umbra/stats_marks.h. The limit of 25% is the live progress's own
// (apps/umbra/figure_marks.h).

#include "stats_marks.h"

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "figure_marks.h"
#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/fraction.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Value;

// The shortest phase whose waits are marked. A wait in a shorter one costs too
// little to look at.
constexpr Seconds kShortestPhase{1.0};

// A figure that a hint shares with what it is about.
struct SharedFigure {
  // The hint's rule.
  std::string_view rule;
  // The figure's name among those of the hint.
  std::string_view figure;
  // The object of the render node, device or product that holds the same
  // figure. Empty when that is the render node, device or product itself.
  std::string_view part;
  // The figure's name in that object.
  std::string_view member;
};

// The figures that tell what a hint is about. src/contract/metric/hints.cc and
// src/contract/metric/device_hints.cc give each rule its figures.
constexpr std::array<SharedFigure, 14> kSharedFigures = {
    SharedFigure{
        .rule = "memory-limit",
        .figure = "peak_rss_bytes",
        .part = "",
        .member = "peak_rss_bytes",
    },
    SharedFigure{
        .rule = "memory-limit",
        .figure = "major_faults",
        .part = "system",
        .member = "major_faults",
    },
    SharedFigure{
        .rule = "memory-stall",
        .figure = "frame_seconds",
        .part = "",
        .member = "seconds",
    },
    SharedFigure{
        .rule = "memory-stall",
        .figure = "memory_stalled_seconds",
        .part = "system",
        .member = "memory_stalled_seconds",
    },
    SharedFigure{
        .rule = "cpu-limit",
        .figure = "frame_seconds",
        .part = "",
        .member = "seconds",
    },
    SharedFigure{
        .rule = "cpu-limit",
        .figure = "throttled_periods",
        .part = "system",
        .member = "throttled_periods",
    },
    SharedFigure{
        .rule = "load-io",
        .figure = "phase_seconds",
        .part = "load",
        .member = "seconds",
    },
    SharedFigure{
        .rule = "load-io",
        .figure = "read_bytes",
        .part = "load",
        .member = "read_bytes",
    },
    SharedFigure{
        .rule = "write-io",
        .figure = "phase_seconds",
        .part = "write",
        .member = "seconds",
    },
    SharedFigure{
        .rule = "write-io",
        .figure = "written_bytes",
        .part = "write",
        .member = "written_bytes",
    },
    SharedFigure{
        .rule = "device-share",
        .figure = "device_passes",
        .part = "",
        .member = "passes",
    },
    SharedFigure{
        .rule = "network-buffer",
        .figure = "film_wait_seconds",
        .part = "",
        .member = "film_wait_seconds",
    },
    SharedFigure{
        .rule = "network-buffer",
        .figure = "received_bytes",
        .part = "",
        .member = "received_bytes",
    },
    SharedFigure{
        .rule = "film-interval",
        .figure = "film_seconds",
        .part = "",
        .member = "film_seconds",
    },
};

// Whether `subject`, a render node, a device or a product, holds the figures
// that `hint` read. A figure that either lacks does not agree.
bool HasFiguresOf(const Value& hint, const Value& subject) {
  const Value* const figures = Child(hint, "figures");
  return figures != nullptr &&
         std::ranges::all_of(kSharedFigures, [&](const SharedFigure& shared) {
           if (shared.rule != Text(hint, "rule")) {
             return true;
           }
           const Value* const part =
               shared.part.empty() ? &subject : Child(subject, shared.part);
           const std::optional<double> read = Number(*figures, shared.figure);
           return part != nullptr && read.has_value() &&
                  Number(*part, shared.member) == read;
         });
}

// What a hint names. A device, or a host, that the rule does not name is empty.
struct HintNames {
  // The rule.
  std::string_view rule;
  // The host of the render node.
  std::string_view host;
  // The device.
  std::string_view device;
};

// kMarked when a hint of `report` that names `names` is about `subject`.
// `others` have the same names. Without any, the names are enough. With some,
// the figures of the hint have to be those of `subject` alone.
Attention HintAmong(const Value& report, const HintNames& names,
                    const Value& subject,
                    std::span<const Value* const> others) {
  const auto is_about = [&](const Value& hint) {
    if (Text(hint, "rule") != names.rule ||
        Text(hint, "render_node") != names.host ||
        Text(hint, "device") != names.device) {
      return false;
    }
    return others.empty() ||
           (HasFiguresOf(hint, subject) &&
            std::ranges::none_of(others, [&hint](const Value* other) {
              return HasFiguresOf(hint, *other);
            }));
  };
  return std::ranges::any_of(Elements(report, "hints"), is_about)
             ? Attention::kMarked
             : Attention::kNormal;
}

// The render nodes of `report` other than `node` that share its host.
std::vector<const Value*> OthersOnHost(const Value& report, const Value& node) {
  std::vector<const Value*> others;
  for (const Value& other : Elements(report, "render_nodes")) {
    if (&other != &node && Text(other, "host") == Text(node, "host")) {
      others.push_back(&other);
    }
  }
  return others;
}

}  // namespace

Attention Either(Attention one, Attention other) {
  return one == Attention::kMarked ? one : other;
}

Attention WaitingOf(std::optional<Seconds> waited,
                    std::optional<Seconds> phase) {
  if (!waited.has_value() || !phase.has_value() || *phase < kShortestPhase ||
      base::quantity::ShareOf(waited->count(), phase->count()) <
          diagnostics::kMarkedFrom) {
    return Attention::kNormal;
  }
  return Attention::kMarked;
}

Attention AttentionOf(const Throttle& throttle) {
  return throttle.IsThrottled() ? Attention::kMarked : Attention::kNormal;
}

Attention HintOn(const Value& report, std::string_view rule) {
  return std::ranges::any_of(
             Elements(report, "hints"),
             [rule](const Value& hint) { return Text(hint, "rule") == rule; })
             ? Attention::kMarked
             : Attention::kNormal;
}

Attention HintOnNode(const Value& report, const Value& node,
                     std::string_view rule) {
  return HintAmong(report,
                   {.rule = rule, .host = Text(node, "host"), .device = {}},
                   node, OthersOnHost(report, node));
}

Attention HintOnDevice(const Value& report, const Value& node,
                       const Value& device) {
  const std::string_view name = Text(device, "name");
  std::vector<const Value*> others;
  for (const Value* const other : OthersOnHost(report, node)) {
    const std::span<const Value> devices = Elements(*other, "devices");
    const auto found = std::ranges::find(
        devices, name,
        [](const Value& candidate) { return Text(candidate, "name"); });
    if (found != devices.end()) {
      others.push_back(&*found);
    }
  }
  return HintAmong(report,
                   {
                       .rule = "device-share",
                       .host = Text(node, "host"),
                       .device = name,
                   },
                   device, others);
}

Attention HintOnWrite(const Value& report, const Value& product) {
  std::vector<const Value*> others;
  for (const Value& other : Elements(report, "products")) {
    if (&other != &product) {
      others.push_back(&other);
    }
  }
  return HintAmong(report, {.rule = "write-io", .host = {}, .device = {}},
                   product, others);
}

Attention HintOnSamples(const Value& report) {
  return Elements(report, "products").size() == 1
             ? HintOn(report, "too-few-passes")
             : Attention::kNormal;
}

}  // namespace umbra::stats
