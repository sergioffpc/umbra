// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats` shows of a run: the figures of its stats files, laid out
// as text for a person, or joined as JSON for a script
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md).
//
// The problem. The stats file of one frame holds hundreds of figures on one
// line of JSON (apps/umbra/stats_report.h). A person cannot read that, and a
// run may have a thousand such files.
//
// The solution. The text has one figure per line, or one subject with what
// belongs to it, such as a file with its size. There are two views, by the
// number of frames.
//
// One frame shows everything. Its time comes first, split by phase, with the
// share of each. Then come the products, the images that it wrote. Then come
// the render nodes, the machines that rendered it, each with its devices. The
// hints, umbra's advice, end it (include/umbra/shared/metric/hints.h):
//
//   Run: cornell_box.usda, /Render/final, umbra 0.5.0 (a1b2c3d4e5f6, Release)
//   Frame default: 8.60 s
//     render: 8.50 s (99%)
//     write: 88 ms (1%)
//     peak RSS: 542 MiB, coordinator node
//   Product output/cornell_box.exr
//     pixels: 262,144
//     ...
//   Render node 1 (render-01)
//     passes: 256, 30.2 passes/s
//     ...
//     Device cpu0 (cpu): fits
//       commit: 2 ms, 35.9 KiB held, 16.3 KiB copied, copy 0 ms
//       ...
//
// Several frames show what they have in common, and which stand out:
//
// 1. The totals: the time of each phase, summed, with its mean per frame. A
//    line above them names the runs that have not completed
//    (apps/umbra/stats_files.h).
// 2. How the frames' times spread, and their render times, each with a
//    sparkline (apps/umbra/stats_spread.h).
// 3. The frames that took over 1.5 times the median, the frames to look at, as
//    a black one (apps/umbra/stats_findings.h), the slowest frame, and the
//    frame with the largest peak memory.
// 4. The IO, summed, that of the checkpoints included
//    (apps/umbra/stats_io.h).
// 5. The hints, one per rule. A hint gives figures of its frame, so the same
//    rule says something different in each frame. The text shows the hint of
//    the slowest frame that fired the rule, and in how many frames it fired.
//
// Missing figures. A figure that is absent or null leaves out its line, or its
// part of a line. So a render node that was lost shows only what the
// coordinator node measured of it. Two lines show only when there is something
// to say: the checkpoints whose write ended since the report of the frame
// before, and how long heat or a power cap slowed a device down. With one
// render node chosen, the checkpoints do not show, since the coordinator node
// writes them.
//
// The numbers are written as in the log
// (include/umbra/base/diagnostic/number_format.h).
//
// On a terminal, the text marks the figures that say something waited or went
// wrong (apps/umbra/stats_marks.h). With MarkStyle::kNone, it is the same
// text without the marks.

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The text of the frame that `report` reports, ending with a newline. `node` is
// the number of a render node. With it, the text shows the run, the frame's
// heading and that render node alone. Fails with kInvalidArgument, naming the
// render nodes there are, when the frame has no render node `node`. `marks`
// says how the figures that deserve attention are drawn.
[[nodiscard]] std::expected<std::string, base::core::Error> FrameText(
    const base::bridge::json::Value& report, std::optional<std::uint64_t> node,
    MarkStyle marks);

// The text of a run of several frames, ending with a newline: the run's
// totals, the spread of its frames' times, and one hint for each rule the
// frames fired. `frames` holds one frame at least. Under the frames'
// heading, one line names each of `not_completed`, with the frames it has
// written: "runs not completed: 25-48 (12 of 24 frames)". There is no
// such line when `not_completed` is empty. `marks` is as for FrameText.
[[nodiscard]] std::string RunText(
    std::span<const FrameFile> frames,
    std::span<const RunNotCompleted> not_completed, MarkStyle marks);

// The reports of `frames` joined into one object, for a script. It holds
// `frames`, the reports as they were read, in order, each with the member
// `findings` (apps/umbra/stats_findings.h), and `totals`:
// - `frames`, how many frames there are;
// - `seconds`, `render_seconds` and `write_seconds`, each summed over the
//   frames;
// - `rays_camera`, `rays_bounce` and `rays_shadow`, the rays by kind, summed,
//   when a frame holds rays;
// - `peak_rss_bytes`, the largest of the coordinator node;
// - the IO, summed, named as IoFiguresOf names it (apps/umbra/stats_io.h). A
//   figure that no frame holds is left out;
// - `dropped_samples_median`, the median of the frames' dropped samples
//   (apps/umbra/stats_findings.h).
[[nodiscard]] base::bridge::json::Value JoinedReport(
    std::span<const FrameFile> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
