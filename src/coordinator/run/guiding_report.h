// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a frame's report shows its learning phase (GuidingReport,
// include/umbra/coordinator/run/frame_report.h): a line of the frame's
// summary in the log, and an object of the frame's line in the stats report.

#pragma once

#include <string>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/coordinator/run/frame_report.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The summary's line of the learning phase `guiding`, as
// "\n  learning: 0.52 s, 1,234 light samples, guided". Empty for a frame with
// no learning phase, or one that stopped.
[[nodiscard]] std::string LearningLineOf(const GuidingReport& guiding);

// The "guiding" object of the frame's line: the outcome ("guided",
// "no_light" or "stopped"), the learning phase's seconds, and the light
// samples trained on.
[[nodiscard]] base::bridge::json::Object GuidingLineOf(
    const GuidingReport& guiding);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
