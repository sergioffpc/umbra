// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats --compare` shows: one run's stats report compared with
// a base run's (docs/adr/0073-umbra-stats-shows-a-runs-report.md). It
// answers whether a change made a render faster or slower, and where.
//
// Frames are matched by their time code. Devices are matched by their name,
// summed over the render nodes, since hosts and render node numbers differ
// between runs. Each figure shows its new value first, then the base's and
// the change in parentheses:
//
//   Frame 1001: 27.80 s (was 31.20 s, −11%)
//     render: 26.70 s (was 30.10 s, −11%) *
//     denoise: 851 ms (was 845 ms, +1%)
//
// A `*` marks a phase whose time changed by more than 5%, when the phase
// took a second or more in either run. Over several frames, the mean time
// a frame decides. A smaller change is within the noise of one render.
//
// The IO of the frames follows, summed over the render nodes and the
// products (apps/umbra/stats_io.h). An IO figure shows when both runs hold
// it, and it is not zero in both. It takes no mark.

#pragma once

#include <expected>
#include <span>
#include <string>

#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The text that compares the run `current` with the run `base`, ending with
// a newline. Fails with kInvalidArgument, naming each run's frames, when
// the runs share no frame.
[[nodiscard]] std::expected<std::string, base::core::Error> CompareText(
    std::span<const FrameFile> base, std::span<const FrameFile> current);

// The comparison of the run `current` with the run `base`, as one JSON
// object for a script. It holds:
// - `base` and `new`, each run's `run` as its reports name it, and its
//   totals over the frames both runs hold: their `frames`, their
//   `seconds`, `render_seconds`, `denoise_seconds`, `write_seconds`,
//   `sync_seconds` and `commit_seconds` summed, the rays by kind,
//   `rays_camera`, `rays_bounce` and `rays_shadow`, when the run holds
//   them, the largest `peak_rss_bytes`, and the IO figures the run holds,
//   named as IoFiguresOf names them;
// - `frames`, one entry per frame both hold, in the new run's order: its
//   `frame`, as its reports give it, and its figures in `base` and `new`,
//   named as in the totals;
// - `only_in_base` and `only_in_new`, the frames one run alone holds.
// Fails as CompareText does.
[[nodiscard]] std::expected<base::bridge::json::Value, base::core::Error>
ComparedReport(std::span<const FrameFile> base,
               std::span<const FrameFile> current);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
