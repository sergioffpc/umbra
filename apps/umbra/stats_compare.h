// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats --compare` shows: the figures of one run beside those of
// another, the base (docs/adr/0073-umbra-stats-shows-a-runs-report.md). This
// file owns the comparison of two runs, and the mark of a change that counts.
//
// The problem. Somebody changes the scene, the settings or umbra itself, and
// renders again. The question is whether the render got faster or slower, and
// where. The stats files of the two runs hold the answer
// (apps/umbra/stats_report.h). But a run may have hundreds of frames, each with
// dozens of figures. And two renders of the same scene never take exactly the
// same time, so most figures differ a little even when nothing changed.
//
// The solution. umbra pairs what the two runs have in common, shows each pair
// on one line, and marks the changes that are too large to be chance.
//
// Pairs of frames. A frame of the new run is compared with the frame of the
// base that has the same time code, its place on the scene's timeline
// (include/umbra/base/quantity/time_code.h). A frame that one run alone holds
// has nothing to be compared with, so it is only named at the end:
//
//   base run   frame 1   frame 2   frame 3
//                 │         │
//   new run    frame 1   frame 2             frame 4
//              ─────────────────   ─────────────────
//              compared            named, not compared
//
// Pairs of devices. The devices of a frame are paired by their name, such as
// `cpu0`. The names of machines and the numbers of render nodes differ from one
// run to the next, so they cannot pair anything. Devices show only when the
// runs share one frame.
//
// Several render nodes may each have a `cpu0`. One entry then stands for all of
// them together, and adds up their passes per second, their rays, their rays
// per second and their waits. Each device's rays per second are its own rays
// over its own busy time, the time it spent on its products less its waits
// (apps/umbra/stats_fields.h). So a run on two equal render nodes shows twice
// the rates of a run on one:
//
//                     passes per second   rays per second
//   cpu0 of node 1    10                  5 million
//   cpu0 of node 2    10                  5 million
//   entry of cpu0     20                  10 million
//
// A line. Each figure shows its new value first. The base's value follows in
// parentheses, with the change in percent of the base's value:
//
//   Frame 1001: 27.80 s (was 31.20 s, −11%)
//     render: 26.70 s (was 30.10 s, −11%) *
//     denoise: 851 ms (was 845 ms, +1%)
//
// The mark. The time of a phase varies a little from one render to the next,
// because the machine does other things too. This variation is called noise. A
// `*` marks a phase whose change is beyond it. Two things have to be true:
//
// - The time changed by more than 5% of the base's time. The render above went
//   from 30.10 s to 26.70 s. That is 3.40 s, and 5% of 30.10 s is about 1.5 s.
// - The phase took a second or more in either run. A phase that goes from
//   100 ms to 200 ms doubles, but it costs a tenth of a second.
//
// When the runs share several frames, their times are added up, and the line
// also gives the mean time per frame. The mark then looks at the mean. Three
// frames that render in 600 ms each take 1.80 s together, but the mean is under
// a second, so there is no mark.
//
// The rays and the IO. Rays have no mark. They come as a total, per sample and
// per second, which tells a scene with longer paths from slower or fewer
// devices (include/umbra/contract/pass/ray_counts.h). The IO comes last among a
// frame's phases, summed over the render nodes and the products
// (apps/umbra/stats_io.h). An IO figure shows when both runs hold it, unless it
// is zero in both. It has no `*` either.
//
// The figures of waiting. On a terminal, a device's wait and the times blocked
// on IO are drawn in reverse video when they deserve attention
// (apps/umbra/stats_marks.h). That says that a value is large, where the `*`
// says that it changed. Each run's value has a mark of its own:
//
//   waiting: [3.00 s] (was 200 ms, +1400%)
//
// The times blocked on IO are sums, marked as apps/umbra/stats_io.h says.
//
// A device of the comparison may add up the waits of several render nodes. Its
// wait is marked when that of one of them is.
//
// Slowed-down devices. Heat or a power cap may slow a device down, and explain
// why it became slower from one run to the other. A device that either run
// slowed down has a line with the time and the reason, always marked:
//
//   throttled: [5.00 s, thermal] (was 0 ms)
//
// The checkpoints have no line. A run writes one every 15 minutes, so their
// number follows how long the run lasts, and not how fast it is.

#pragma once

#include <expected>
#include <span>
#include <string>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The text that compares the run `current`, the new one, with the run `base`.
// It ends with a newline. When the runs share one frame, the text shows its
// phases and its devices. When they share several, it shows the totals of the
// shared frames, then a line for each. Fails with kInvalidArgument, naming
// each run's frames, when the runs share no frame. `marks` says how the figures
// that deserve attention are drawn.
[[nodiscard]] std::expected<std::string, base::core::Error> CompareText(
    std::span<const FrameFile> base, std::span<const FrameFile> current,
    MarkStyle marks);

// The comparison of the run `current` with the run `base`, as one JSON
// object for a script. It holds:
// - `base` and `new`, the identity and the totals of each run, listed below;
// - `frames`, one entry per frame that both runs hold, in the new run's
//   order. An entry has the frame's time code as `frame`, null for the
//   default time, and the frame's figures in `base` and in `new`, named as in
//   the totals;
// - `only_in_base` and `only_in_new`, the time codes of the frames that one
//   run alone holds.
//
// The totals of a run cover only the frames that both runs hold. They are:
// - `run`, the run's identity, as its reports give it;
// - `frames`, how many frames the totals cover;
// - `seconds`, `render_seconds`, `denoise_seconds`, `write_seconds`,
//   `sync_seconds` and `commit_seconds`, each summed over the frames. A
//   frame's sync and commit are those of its slowest render node;
// - `peak_rss_bytes`, the largest of the coordinator node, or null;
// - `rays_camera`, `rays_bounce` and `rays_shadow`, the rays by kind, when
//   the run holds them;
// - the IO figures that the run holds, named as IoFiguresOf names them.
//
// Fails as CompareText does.
[[nodiscard]] std::expected<base::bridge::json::Value, base::core::Error>
ComparedReport(std::span<const FrameFile> base,
               std::span<const FrameFile> current);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
