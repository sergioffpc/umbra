// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames of a run that deserve a look, and why
// (docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md).
// This file owns the findings, their rules, and how the text and the JSON show
// them.
//
// The problem. A frame can be wrong and still be written with success: it can
// be black, or lose some of its samples. Nothing stops the run, and the fault
// is found when somebody watches the movie.
//
// The solution. The report of each frame already holds what shows such a fault,
// measured by the coordinator node and the render nodes that wrote it. Three
// rules read it, and none of them has a threshold:
//
// - black: a product whose color has no pixel that holds light. Its count of
//   such pixels, `lit_pixels`, is 0
//   (include/umbra/coordinator/image/lit_pixels.h). A product with no count is
//   never black;
// - samples dropped: the devices dropped at least one sample of the frame as
//   not a number or infinite. The finding gives the total, and the device that
//   dropped the most;
// - sat out: a device sat the frame out, as its memory was too small for it.
//
// Under the frames whose time stands out, the text names each frame with a
// finding on a line of its own, with all its findings:
//
//   frames to look at: 3 of 240
//     frame 47    black in beauty.exr
//     frame 112   1,204 samples dropped as NaN or infinite (most on gpu1)
//     frame 113   gpu0 sat out; black
//
// The findings of one frame are joined by "; ". A frame whose every product
// with a count is black says only "black". A device is named by
// its name alone when the frame has one render node, and by its host and its
// name when it has several, as "render-02 gpu0". The first kFramesNamed frames
// are named, and a last line counts the rest. A run with no finding shows
// "frames to look at: none".
//
// A finding is a warning: only the user knows whether a black frame is a fault
// or the shot. So the findings never change the exit status of `umbra stats`.
//
// The JSON gives each frame a member `findings`, an array with one object per
// finding, empty when there is none:
//
//   {"kind": "black", "product": "beauty.exr"}
//   {"kind": "sat_out", "host": "render-01", "device": "gpu0"}
//   {"kind": "dropped_samples", "samples": 1204,
//    "most": {"host": "render-01", "device": "gpu1", "samples": 1180}}

#pragma once

#include <cstddef>
#include <span>
#include <string>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The most frames with findings that the text names. The rest are counted.
inline constexpr std::size_t kFramesNamed = 20;

// The findings of the frame of `report`, as one line: "black in beauty.exr",
// "gpu0 sat out; 30 samples dropped as NaN or infinite (most on cpu0)". Empty
// when the frame has none.
[[nodiscard]] std::string FindingsText(const base::bridge::json::Value& report);

// The findings of the frame of `report`, as the array of the JSON that the
// file's description shows. Empty when the frame has none.
[[nodiscard]] base::bridge::json::Array FindingsOf(
    const base::bridge::json::Value& report);

// `report` with the member `findings`, the array of FindingsOf. A report that
// is not an object stays as it is.
[[nodiscard]] base::bridge::json::Value WithFindings(
    const base::bridge::json::Value& report);

// Adds the section of the frames of `frames` that deserve a look, as the file's
// description shows, at depth 1.
void AddFramesToLookAt(Lines& lines, std::span<const FrameFile> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
