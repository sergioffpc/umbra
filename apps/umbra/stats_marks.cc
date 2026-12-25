// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` decides that a figure is marked. The rules are in
// apps/umbra/stats_marks.h. The limit of 25% is the live progress's own
// (apps/umbra/figure_marks.h).

#include "stats_marks.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>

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

Attention HintOn(const Value& report, const HintSubject& subject) {
  const auto is_about = [&subject](const Value& hint) {
    return Text(hint, "rule") == subject.rule &&
           (subject.render_node.empty() ||
            Text(hint, "render_node") == subject.render_node) &&
           (subject.device.empty() || Text(hint, "device") == subject.device);
  };
  return std::ranges::any_of(Elements(report, "hints"), is_about)
             ? Attention::kMarked
             : Attention::kNormal;
}

Attention WriteHintOn(const Value& report, std::string_view file) {
  // src/contract/metric/hints.cc writes the finding.
  const std::string start = std::format("writing {} was blocked", file);
  const auto is_about = [&start](const Value& hint) {
    return Text(hint, "rule") == "write-io" &&
           Text(hint, "finding").starts_with(start);
  };
  return std::ranges::any_of(Elements(report, "hints"), is_about)
             ? Attention::kMarked
             : Attention::kNormal;
}

}  // namespace umbra::stats
