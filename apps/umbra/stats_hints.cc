// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` chooses the hints it shows. What it shows of them is in
// apps/umbra/stats_hints.h.
//
// It goes through the hints of the frames in order, and keeps one entry for
// each rule. The entry holds the hint of the slowest frame so far, and the
// count of the frames. A frame that fires a rule twice, for two render nodes,
// counts once.

#include "stats_hints.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/identity/network.h"
#include "umbra/contract/metric/hints.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Value;

// The hint of a report's `hints` entry, as the log writes it.
std::string HintText(const Value& hint) {
  return contract::metric::HintLine({
      .rule = std::string(Text(hint, "rule")),
      .render_node =
          base::identity::HostName(std::string(Text(hint, "render_node"))),
      .device = std::string(Text(hint, "device")),
      .figures = {},
      .finding = std::string(Text(hint, "finding")),
      .remedy = std::string(Text(hint, "remedy")),
  });
}

// A rule's hints over a run: the hint shown, and how many frames fired it.
struct RuleHints {
  // The rule's name, as the hints give it.
  std::string_view rule;
  // The hint shown: the one of the slowest frame that fired the rule.
  const Value* hint;
  // The report of that frame.
  const Value* frame;
  // The frames that fired the rule.
  std::uint64_t frames = 0;
  // The last frame that fired the rule, so that a frame counts once.
  const Value* last;
};

// Counts `hint` of the frame `report` in `fired`. When its rule is there
// already, the hint of the slower of the two frames stays as the one shown.
void Fire(std::vector<RuleHints>& fired, const Value& report,
          const Value& hint) {
  const std::string_view rule = Text(hint, "rule");
  const auto found = std::ranges::find(fired, rule, &RuleHints::rule);
  if (found == fired.end()) {
    fired.push_back({
        .rule = rule,
        .hint = &hint,
        .frame = &report,
        .frames = 1,
        .last = &report,
    });
    return;
  }
  if (found->last != &report) {
    ++found->frames;
    found->last = &report;
  }
  if (TimeOf(report, "seconds").value_or(Seconds()) >
      TimeOf(*found->frame, "seconds").value_or(Seconds())) {
    found->hint = &hint;
    found->frame = &report;
  }
}

}  // namespace

void AddHints(Lines& lines, std::span<const Value* const> reports) {
  std::vector<RuleHints> fired;
  for (const Value* const report : reports) {
    for (const Value& hint : Elements(*report, "hints")) {
      Fire(fired, *report, hint);
    }
  }
  for (const RuleHints& rule : fired) {
    lines.Add(0, HintText(*rule.hint));
    if (reports.size() > 1) {
      lines.Add(3, std::format("in {} of {}, as in frame {}, the slowest",
                               rule.frames,
                               Counted(reports.size(), "frame", "frames"),
                               FrameName(*rule.frame)));
    }
  }
}

}  // namespace umbra::stats
