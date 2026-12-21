// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats` shows of a run's stats report
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md). It reads the stats
// files of a run directory (apps/umbra/stats_report.h). It lays out their
// figures as text, one figure, or one subject with its qualifiers, per line.
// The frame summary and the cluster map are laid out the same way.
//
// A run of one frame shows the frame's detail. The frame's time comes
// first, split by phase. Each product, each render node and each of its
// devices follows, then the frame's hints:
//
//   Run: examples/cornell_box.usda, /Render/final, umbra 0.5.0
//   Frame default: 9.34 s
//     render: 8.50 s (91%)
//     denoise: 753 ms (8%)
//     write: 88 ms (1%)
//     peak RSS: 542 MiB, coordinator node
//   Product output/cornell_box/final/default/cornell_box.exr
//     pixels: 262,144
//     ...
//   Render node 1 (eb173cc12f44)
//     passes: 256, 30.2 passes/s
//     ...
//     Device cpu0 (cpu): fits
//       commit: 2 ms, 35.9 KiB held, 16.2 KiB copied
//       ...
//
// A run of several frames shows the run's totals by phase. A line under
// the frames' heading names the runs joined that have not completed. How the
// frames' times and render times spread follows, each with its sparkline
// (apps/umbra/stats_spread.h), and the frames whose time stands out. Its
// slowest frame, its largest peak memory and its IO summed
// (apps/umbra/stats_io.h) come next. The hints end it, one for each rule:
// the hint of the slowest frame that fired the rule, and how many frames
// fired it. A hint's figures are its frame's, so each frame's hint of a
// rule differs.
//
// The text reads only the fields it shows. A field that is absent or null
// leaves out its line, or its part of a line. So a lost render node shows
// the coordinator node's measures of it alone, and a product without a denoise
// shows no denoise. The numbers are formatted as the log formats them
// (include/umbra/base/diagnostic/number_format.h).

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The text of the frame that `report` reports, ending with a newline. With
// `node`, it shows the run, the frame's heading and that render node alone.
// Fails with kInvalidArgument, naming the render nodes there are, when the
// frame has no render node `node`.
[[nodiscard]] std::expected<std::string, base::core::Error> FrameText(
    const base::bridge::json::Value& report, std::optional<std::uint64_t> node);

// The text of a run of several frames, ending with a newline: the run's
// totals, the spread of its frames' times, and one hint for each rule the
// frames fired. `frames` holds one frame at least. Under the frames'
// heading, one line names each of `not_completed`, with the frames it has
// written: "runs not completed: 25-48 (12 of 24 frames)". There is no
// such line when `not_completed` is empty.
[[nodiscard]] std::string RunText(
    std::span<const FrameFile> frames,
    std::span<const RunNotCompleted> not_completed);

// The reports of `frames` joined into one object, for a script. It holds
// `frames`, the reports as they were read, in order, and `totals`. The
// totals are the `frames` counted, and their `seconds`, `render_seconds`,
// `denoise_seconds` and `write_seconds` summed, and the rays summed by
// kind, `rays_camera`, `rays_bounce` and `rays_shadow`, when a frame holds
// rays. They also give the largest
// `peak_rss_bytes` of the coordinator node, and the IO summed, named as
// IoFiguresOf names it (apps/umbra/stats_io.h). An IO figure no frame
// holds is left out.
[[nodiscard]] base::bridge::json::Value JoinedReport(
    std::span<const FrameFile> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
