// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames of a run that deserve a look, and why
// (docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md,
// docs/adr/0106-umbra-stats-names-the-frames-that-stand-out-by-rules-with-a-threshold.md).
// This file owns the findings, their rules, and how the text and the JSON show
// them.
//
// The problem. A frame can be wrong and still be written with success: it can
// be black or almost black, flash brighter or darker than the frames around
// it, or lose some of its samples. Nothing stops the run, and the fault is
// found when somebody watches the movie.
//
// The solution. The report of each frame already holds what shows such a fault,
// measured by the coordinator node and the render nodes that wrote it: the
// pixels of each product's color that hold light, and its mean luminance
// (include/umbra/coordinator/image/lit_pixels.h). Five rules read it:
//
// - black: a product whose color has no pixel that holds light. Its count of
//   such pixels, `lit_pixels`, is 0. A product with no count is never black;
// - almost black: a product with at least 1 pixel lit, and fewer than
//   kAlmostBlackShare of its pixels;
// - brightness jump: a product whose mean luminance is at least kJumpFactor
//   times that of the same product in both neighboring frames, or at most
//   1 / kJumpFactor of it in both. A change that lasts, as at a cut, differs
//   from one neighbor only, so it is no jump;
// - samples dropped: the devices dropped at least one sample of the frame as
//   not a number or infinite. When most frames of the run drop some, only a
//   frame at kDroppedOverMedian times the median or more is named. The
//   finding gives the total, and the device that dropped the most;
// - sat out: a device sat the frame out, as its memory was too small for it.
//
// The thresholds are constants: a finding is a warning, and only the user
// knows whether a frame is a fault or the shot. So the findings never change
// the exit status of `umbra stats`.
//
// Neighbors. The neighbors of a frame are the frames before and after it in
// the section. One is missing when the time codes around the frame are further
// apart than the smallest step between two frames of the section, as when a
// run is not completed. A frame with a neighbor missing, or with no report of
// the mean luminance on either side, is never judged for a jump. Nor is a
// comparison where a mean is 0 or below: that frame is black or almost black.
//
// The median of the dropped samples is the middle of the frames' counts, and
// the lower of the two middle counts for an even number of frames. A run of
// one frame that drops and one that does not then has a median of 0, and the
// rule is the same as with no threshold.
//
// Under the frames whose time stands out, the text names each frame with a
// finding on a line of its own, with all its findings:
//
//   frames to look at: 3 of 240
//     most frames drop samples: median 12 per frame
//     frame 47    almost black in beauty.exr (0.3% of pixels lit)
//     frame 112   2.6× brighter than its neighbors in beauty.exr
//     frame 113   1,204 samples dropped as NaN or infinite (most on gpu1)
//
// The line of the median shows only when the median is above 0. The findings
// of one frame are joined by "; ". A frame whose every product with a count is
// black says only "black", and one whose every such product is almost black
// says only "almost black". A device is named by its name alone when the frame
// has one render node, and by its host and its name when it has several, as
// "render-02 gpu0". The first kFramesNamed frames are named, and a last line
// counts the rest. A run with no finding shows "frames to look at: none".
//
// The JSON gives each frame a member `findings`, an array with one object per
// finding, empty when there is none:
//
//   {"kind": "black", "product": "beauty.exr"}
//   {"kind": "almost_black", "product": "beauty.exr", "lit_fraction": 0.003}
//   {"kind": "brightness_jump", "product": "beauty.exr",
//    "direction": "brighter", "factor": 2.6}
//   {"kind": "sat_out", "host": "render-01", "device": "gpu0"}
//   {"kind": "dropped_samples", "samples": 1204,
//    "most": {"host": "render-01", "device": "gpu1", "samples": 1180}}

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The most frames with findings that the text names. The rest are counted.
inline constexpr std::size_t kFramesNamed = 20;

// The share of a product's pixels below which a lit product is almost black:
// 1%.
inline constexpr double kAlmostBlackShare = 0.01;

// How many times brighter or darker than both its neighbors a product is when
// it jumps: 2, one stop.
inline constexpr double kJumpFactor = 2.0;

// How many times the run's median of dropped samples a frame drops, at least,
// to be named for them when the median is above 0.
inline constexpr std::uint64_t kDroppedOverMedian = 10;

// What the rules read of a whole section of frames, once for all of them.
struct RunFigures {
  // The median of the frames' dropped samples, as the file's description
  // says.
  std::uint64_t dropped_median = 0;
  // The smallest step between the time codes of two frames that follow one
  // another. None when fewer than two frames have a time code.
  std::optional<base::quantity::TimeCodeInterval> step;
};

// The frames around one frame, which the rules that compare frames read. A
// frame shown alone has none: it is never judged for a jump, and its dropped
// samples are judged as if the median were 0.
struct Surroundings {
  // The report of the frame before, or null when it is missing.
  const base::bridge::json::Value* UMBRA_NULLABLE before = nullptr;
  // The report of the frame after, or null when it is missing.
  const base::bridge::json::Value* UMBRA_NULLABLE after = nullptr;
  // The median of the run's dropped samples.
  std::uint64_t dropped_median = 0;
};

// The figures of `frames`, in the order of their time codes.
[[nodiscard]] RunFigures RunFiguresOf(std::span<const FrameFile> frames);

// The frames around frame `index` of `frames`, whose figures are `run`.
// `index` is below the number of frames. The reports it points at are those of
// `frames`, and live as long.
[[nodiscard]] Surroundings SurroundingsOf(std::span<const FrameFile> frames,
                                          std::size_t index,
                                          const RunFigures& run);

// The findings of the frame of `report`, amid `around`, as one line: "black in
// beauty.exr", "gpu0 sat out; 30 samples dropped as NaN or infinite (most on
// cpu0)". Empty when the frame has none.
[[nodiscard]] std::string FindingsText(const base::bridge::json::Value& report,
                                       const Surroundings& around);

// The findings of the frame of `report`, amid `around`, as the array of the
// JSON that the file's description shows. Empty when the frame has none.
[[nodiscard]] base::bridge::json::Array FindingsOf(
    const base::bridge::json::Value& report, const Surroundings& around);

// `report` with the member `findings`, the array of FindingsOf. A report that
// is not an object stays as it is.
[[nodiscard]] base::bridge::json::Value WithFindings(
    const base::bridge::json::Value& report, const Surroundings& around);

// Adds the section of the frames of `frames` that deserve a look, as the file's
// description shows, at depth 1.
void AddFramesToLookAt(Lines& lines, std::span<const FrameFile> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
