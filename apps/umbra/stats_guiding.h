// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` shows path guiding: the learning phase of a frame, and how
// many frames of a run were guided. The coordinator node writes the figures,
// in each frame's "guiding" object (src/coordinator/run/guiding_report.h).
//
// A guided frame shows its learning phase among its phases, then a block of
// its own:
//
//   Frame 12: 9 min 4 s
//     learning: 2.41 s (0.4%)
//     render: 8 min 58 s (98.9%)
//   Guiding: on
//     trace: 2.18 s, 16 passes of 960 × 402, 1 camera, render node 1 (rn01)
//     train: 320 ms, 4 rounds, 8.2M samples
//     field: 214 regions, 616 KiB, sent to 3 render nodes in 70 ms
//
// An unguided frame shows one line, with the reason: "Guiding: off,
// umbra:pathGuiding is off". A run's totals say how many frames were
// guided.

#pragma once

#include <span>
#include <string>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The learning phase of a frame, from its "guiding" object: its time and its
// share of `whole`. Empty for a frame with no learning phase.
[[nodiscard]] std::string LearningLine(const base::bridge::json::Value& report,
                                       Seconds whole);

// Adds the "Guiding" block of the frame of `report`, as the file's description
// shows. Adds nothing for a report with no "guiding" object.
void AddGuiding(Lines& lines, const base::bridge::json::Value& report);

// How many of `frames` were guided: "23 of 24 frames". Empty when no frame
// has a "guiding" object.
[[nodiscard]] std::string GuidedFramesText(std::span<const FrameFile> frames);

// The learning phases of `frames`, summed.
[[nodiscard]] Seconds LearningOf(std::span<const FrameFile> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
