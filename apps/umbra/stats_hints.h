// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The hints that end the text of `umbra stats` (apps/umbra/stats_view.h). A
// hint is umbra's advice on what held the render back
// (include/umbra/contract/metric/hints.h).
//
// The problem. A hint gives figures of its frame. So in a run of a hundred
// frames that all wait for the same disk, one rule gives a hundred hints, each
// a little different from the others. Showing them all would bury the text.
//
// The solution. The text shows one hint for each rule: that of the slowest
// frame that fired the rule. A line under it counts the frames:
//
//   hint: loading the stage was blocked on IO 2.00 s of its 3.00 s (67%) ...
//         in 47 of 48 frames, as in frame 2, the slowest

#pragma once

#include <span>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// Adds one hint per rule that the frames of `reports` fired, in the order in
// which the rules first fired. Over several frames, a line under the hint says
// how many fired the rule, and which frame's hint it is.
void AddHints(Lines& lines,
              std::span<const base::bridge::json::Value* const> reports);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
