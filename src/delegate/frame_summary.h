// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The info lines that sum up a frame and a render of several frames, read
// from their statistics (include/umbra/delegate/frame_statistics.h), as
// docs/adr/0023-phases-are-timed-and-reported.md words them:
//
//   Frame 1001: 1 min 19 s (sync 2.31 s, commit 3.12 s, render 1 min 12 s,
//     denoise 845 ms, write 96 ms), peak RSS 9.8 GiB
//   Rendered 2 frames in 2 min 33 s (load 412 ms; per frame: sync 1.25 s,
//     commit 1.59 s, render 1 min 12 s, denoise 848 ms, write 95 ms),
//     peak RSS 9.8 GiB
//
// (each one line). A frame's render, denoise and write are summed over its
// products; the merge is named in neither line, though the totals include
// it. Denoise is named only when a product denoised. The peak RSS is the
// process's own, since it started: a property of umbra's work alone, which
// two runs of the same scene give alike, unlike the free memory of the
// machine.

#ifndef UMBRA_DELEGATE_FRAME_SUMMARY_H_
#define UMBRA_DELEGATE_FRAME_SUMMARY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/core/safety.h"
#include "umbra/delegate/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The phases with an info line, each summed over a frame's products, or
// over frames.
struct PhaseSums {
  // The syncs' time: one per frame.
  PhaseTime sync{};
  // The commits' time: one per frame.
  PhaseTime commit{};
  // The renders' time: one per product of each frame, the merges left out.
  PhaseTime render{};
  // The writes' time: one file per product of each frame.
  PhaseTime write{};
  // The denoises' time; none when no product denoised, and the lines then
  // do not name it.
  std::optional<PhaseTime> denoise;
};

// The host's peak resident set size since umbra started, in bytes, from
// getrusage; 0 when it cannot be read.
[[nodiscard]] std::uint64_t PeakRssBytes();

// The phases of `frame`, its products' summed.
[[nodiscard]] PhaseSums SumsOf(const FrameStatistics& frame);

// The info line of `frame`, once its time and peak RSS are set. It names the
// frame by its time code, or `Frame default` at the default time of a stage
// without time codes.
[[nodiscard]] std::string FrameSummary(const FrameStatistics& frame);

// The info line of a render of `frames` frames that took `total`, from the
// start of loading the stage to the end of its last write, whose load is
// `load`, whose frames' phases sum to `sums`, and whose peak RSS is
// `peak_rss_bytes`: the load's time, then each other phase's mean per frame.
[[nodiscard]] std::string RenderSummary(std::size_t frames, PhaseTime total,
                                        const LoadStatistics& load,
                                        const PhaseSums& sums,
                                        std::uint64_t peak_rss_bytes);

// Adds `frame`'s phases to `sums`.
void Accumulate(PhaseSums& sums, const PhaseSums& frame);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_FRAME_SUMMARY_H_
