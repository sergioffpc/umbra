// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The summary line and the stats object of a frame's learning phase
// (src/coordinator/run/guiding_report.h).

#include "guiding_report.h"

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/contract/product/image.h"
#include "umbra/coordinator/run/frame_report.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::contract::metric::SecondsOf;

// Whether the frame of `guiding` had a learning phase that ran to its end.
bool HasLearned(const GuidingReport& guiding) {
  return guiding.outcome == GuidingOutcome::kGuided ||
         guiding.outcome == GuidingOutcome::kNoLight;
}

// The width and the height of each of `images`: [[960, 402]].
Value SizesOf(const std::vector<contract::product::PixelWindow>& images) {
  return contract::metric::ArrayOf(
      images, [](const contract::product::PixelWindow& image) {
        return Value(Array{Value(image.width()), Value(image.height())});
      });
}

// `value` when the frame of `guiding` had a learning phase, and null
// otherwise.
Value IfLearned(const GuidingReport& guiding, Value value) {
  return HasLearned(guiding) ? std::move(value) : Value();
}

}  // namespace

std::string_view OffReasonOf(GuidingOutcome outcome) {
  switch (outcome) {
    case GuidingOutcome::kGuided:
      return {};
    case GuidingOutcome::kOffInScene:
      return "umbra:pathGuiding is false";
    case GuidingOutcome::kOffOnGpus:
      return "umbra:pathGuiding is not authored, and a run on GPU devices is "
             "unguided by default";
    case GuidingOutcome::kNoOwnRenderNode:
      return "the coordinator node has no render node of its own";
    case GuidingOutcome::kNoLight:
      return "the learning phase found no light";
    case GuidingOutcome::kStopped:
      return "the run stopped during the learning phase";
  }
  return {};
}

std::string LearningLineOf(const GuidingReport& guiding) {
  if (!HasLearned(guiding)) {
    return {};
  }
  return std::format("\n  learning: {}, {}",
                     base::diagnostic::FormatDuration(guiding.learning),
                     guiding.outcome == GuidingOutcome::kGuided
                         ? "guided"
                         : "unguided, no light found");
}

Object GuidingLineOf(const GuidingReport& guiding) {
  const std::string_view reason = OffReasonOf(guiding.outcome);
  return {
      {.name = "guided", .value = guiding.outcome == GuidingOutcome::kGuided},
      {.name = "off_reason", .value = reason.empty() ? Value() : Value(reason)},
      {
          .name = "seconds",
          .value = IfLearned(guiding, SecondsOf(guiding.learning)),
      },
      {
          .name = "trace_seconds",
          .value = IfLearned(guiding, SecondsOf(guiding.trace)),
      },
      {
          .name = "train_seconds",
          .value = IfLearned(guiding, SecondsOf(guiding.train)),
      },
      {
          .name = "send_seconds",
          .value = IfLearned(guiding, SecondsOf(guiding.send)),
      },
      {
          .name = "render_node",
          .value = IfLearned(guiding, std::to_underlying(guiding.render_node)),
      },
      {.name = "cameras", .value = IfLearned(guiding, guiding.cameras)},
      {.name = "rounds", .value = IfLearned(guiding, guiding.rounds)},
      {.name = "passes", .value = IfLearned(guiding, guiding.passes)},
      {.name = "images", .value = IfLearned(guiding, SizesOf(guiding.images))},
      {.name = "samples", .value = IfLearned(guiding, guiding.samples)},
      {.name = "regions", .value = IfLearned(guiding, guiding.regions)},
      {.name = "field_bytes", .value = IfLearned(guiding, guiding.field_bytes)},
      {.name = "sent_to", .value = IfLearned(guiding, guiding.sent_to)},
  };
}

}  // namespace umbra::coordinator::run
