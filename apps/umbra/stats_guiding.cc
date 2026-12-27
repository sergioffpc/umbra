// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The lines of path guiding that `umbra stats` shows
// (apps/umbra/stats_guiding.h).

#include "stats_guiding.h"

#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Value;

// The host of render node `number` of `report`, or empty.
std::string_view HostOf(const Value& report, std::uint64_t number) {
  for (const Value& node : Elements(report, "render_nodes")) {
    if (Count(node, "number") == number) {
      return Text(node, "host");
    }
  }
  return {};
}

// Whether `guiding` says that its frame was guided.
bool IsGuided(const Value& guiding) {
  const Value* const UMBRA_NULLABLE guided =
      base::bridge::json::Find(guiding, "guided");
  if (guided == nullptr) {
    return false;
  }
  const bool* const UMBRA_NULLABLE value = std::get_if<bool>(&guided->data());
  return value != nullptr && *value;
}

// The trace line of `guiding`, in the frame of `report`.
std::string TraceLine(const Value& report, const Value& guiding) {
  const std::uint64_t node = Count(guiding, "render_node").value_or(0);
  const std::string_view host = HostOf(report, node);
  return Joined({
      DurationPart(TimeOf(guiding, "trace_seconds")),
      CountPart(Count(guiding, "passes"), "pass", "passes"),
      CountPart(Count(guiding, "cameras"), "camera", "cameras"),
      host.empty() ? std::format("render node {}", node)
                   : std::format("render node {} ({})", node, host),
  });
}

}  // namespace

std::string LearningLine(const Value& report, Seconds whole) {
  const Value* const UMBRA_NULLABLE guiding = Child(report, "guiding");
  if (guiding == nullptr) {
    return {};
  }
  const auto time = TimeOf(*guiding, "seconds");
  return time.has_value()
             ? std::format("{} ({})", Duration(*time), Percentage(*time, whole))
             : std::string();
}

void AddGuiding(Lines& lines, const Value& report) {
  const Value* const UMBRA_NULLABLE guiding = Child(report, "guiding");
  if (guiding == nullptr) {
    return;
  }
  if (!IsGuided(*guiding)) {
    lines.Add(0, std::format("Guiding: off, {}", Text(*guiding, "off_reason")));
    return;
  }
  lines.Add(0, "Guiding: on");
  lines.Add(1, "trace", TraceLine(report, *guiding));
  lines.Add(1, "train",
            Joined({
                DurationPart(TimeOf(*guiding, "train_seconds")),
                CountPart(Count(*guiding, "rounds"), "round", "rounds"),
                CountPart(Count(*guiding, "samples"), "sample", "samples"),
            }));
  const auto sent_to = Count(*guiding, "sent_to");
  lines.Add(
      1, "field",
      Joined({
          CountPart(Count(*guiding, "regions"), "region", "regions"),
          BytesPart(Size(*guiding, "field_bytes")),
          sent_to.has_value()
              ? std::format("sent to {} in {}",
                            Counted(*sent_to, "render node", "render nodes"),
                            DurationPart(TimeOf(*guiding, "send_seconds")))
              : std::string(),
      }));
}

std::string GuidedFramesText(std::span<const FrameFile> frames) {
  std::uint64_t reported = 0;
  std::uint64_t guided = 0;
  for (const FrameFile& frame : frames) {
    if (const Value* const UMBRA_NULLABLE guiding =
            Child(frame.report, "guiding")) {
      ++reported;
      guided += IsGuided(*guiding) ? 1 : 0;
    }
  }
  return reported == 0 ? std::string()
                       : std::format("{} of {}", guided,
                                     Counted(reported, "frame", "frames"));
}

Seconds LearningOf(std::span<const FrameFile> frames) {
  Seconds learning{};
  for (const FrameFile& frame : frames) {
    if (const Value* const UMBRA_NULLABLE guiding =
            Child(frame.report, "guiding")) {
      learning += TimeOf(*guiding, "seconds").value_or(Seconds());
    }
  }
  return learning;
}

}  // namespace umbra::stats
