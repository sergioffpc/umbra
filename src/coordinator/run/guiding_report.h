// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame's report shows its learning phase (GuidingReport,
// include/umbra/coordinator/run/frame_report.h): a line of the frame's
// summary in the log, and an object of the frame's line in the stats report.

#pragma once

#include <string>
#include <string_view>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/coordinator/run/frame_report.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// Why a frame with `outcome` rendered unguided, as the stats report says it:
// "umbra:pathGuiding is false". Empty for a guided frame.
[[nodiscard]] std::string_view OffReasonOf(GuidingOutcome outcome);

// The summary's line of the learning phase `guiding`, as
// "\n  learning: 2.41 s, guided". Empty for a frame with no learning phase.
[[nodiscard]] std::string LearningLineOf(const GuidingReport& guiding);

// The "guiding" object of the frame's line: whether the frame was guided,
// why not, and the figures of its learning phase. A frame with no learning
// phase has null figures.
[[nodiscard]] base::bridge::json::Object GuidingLineOf(
    const GuidingReport& guiding);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
