// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What `umbra stats` shows of the denoise of a scene's frames: the figures
// that `umbra denoise` wrote into `stats.denoise.json`
// (include/umbra/denoise/denoise_stats.h).
//
// The problem. The stats files of the frames say how the render went
// (apps/umbra/stats_view.h). The frames are denoised later, by another
// command, and its figures lie in a file of their own in the settings'
// directory. The user asks about the scene, and wants both.
//
// The solution. A section of the denoise follows the frames, one line per
// product: the frames denoised, how many of them were not finished, the time
// of their denoise summed, and the kinds of device that denoised them:
//
//   Denoise
//     /Render/beauty: 24 frames, 2 not finished, 1 min 2 s, cpu
//
// With --frame, the section shows that frame's entries, one line per product:
//
//   Denoise
//     /Render/beauty: 2.50 s, cpu, finished
//
// With --json, the entries are the member `denoise` of the joined object,
// beside `frames` and `totals`, as the file holds them: those of the frame
// alone with --frame. --node and --compare leave them out. A settings'
// directory without the file has no section, and that is no error. umbra
// stats reads the file alone, and opens no frame's file to confirm an entry.

#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/denoise/denoise_stats.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The entries of `frames` of the frame named `name`, as FrameName names a
// frame: "1001", "12.5", or "default" for the default time. In their order.
[[nodiscard]] std::vector<denoise::DenoisedFrame> FrameEntries(
    std::span<const denoise::DenoisedFrame> frames, std::string_view name);

// The section of `frames`, ending with a newline: a heading, then one line
// per product, in the order of the entries. Empty when there is no entry.
[[nodiscard]] std::string DenoiseText(
    std::span<const denoise::DenoisedFrame> frames);

// The section of `frames`, the entries of one frame, as --frame shows them:
// a heading, then one line per entry. Empty when there is no entry.
[[nodiscard]] std::string FrameDenoiseText(
    std::span<const denoise::DenoisedFrame> frames);

// `joined`, the object of JoinedReport (apps/umbra/stats_view.h), with the
// member `denoise` after its own: the entries of `frames`, as the file holds
// them.
[[nodiscard]] base::bridge::json::Value WithDenoise(
    const base::bridge::json::Value& joined,
    std::span<const denoise::DenoisedFrame> frames);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
