// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The summary line and the stats object of a frame's learning phase
// (src/coordinator/run/guiding_report.h).

#include "guiding_report.h"

#include <format>
#include <string>
#include <string_view>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/coordinator/run/frame_report.h"

namespace umbra::coordinator::run {
namespace {

// The name of `outcome` in the report.
std::string_view OutcomeName(GuidingOutcome outcome) {
  switch (outcome) {
    case GuidingOutcome::kOff:
      return "off";
    case GuidingOutcome::kGuided:
      return "guided";
    case GuidingOutcome::kNoLight:
      return "no_light";
    case GuidingOutcome::kStopped:
      return "stopped";
  }
  return "off";
}

}  // namespace

std::string LearningLineOf(const GuidingReport& guiding) {
  switch (guiding.outcome) {
    case GuidingOutcome::kGuided:
      return std::format(
          "\n  learning: {}, {} light samples, guided",
          base::diagnostic::FormatDuration(guiding.learning),
          base::diagnostic::FormatCount(guiding.samples.Value()));
    case GuidingOutcome::kNoLight:
      return std::format("\n  learning: {}, no light found, unguided",
                         base::diagnostic::FormatDuration(guiding.learning));
    case GuidingOutcome::kOff:
    case GuidingOutcome::kStopped:
      return {};
  }
  return {};
}

base::bridge::json::Object GuidingLineOf(const GuidingReport& guiding) {
  return {
      {.name = "outcome", .value = OutcomeName(guiding.outcome)},
      {
          .name = "learning_seconds",
          .value = contract::metric::SecondsOf(guiding.learning),
      },
      {.name = "light_samples", .value = guiding.samples},
  };
}

}  // namespace umbra::coordinator::run
