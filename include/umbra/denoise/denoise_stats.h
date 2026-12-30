// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The file of figures that `umbra denoise` writes of its frames,
// `stats.denoise.json`. This file owns what the file holds, and how it is
// joined, written and read.
//
// The problem. `umbra denoise` ends with one summary line on stderr. The log
// scrolls away, and a script cannot read it. The figures of a render's frames
// stay in their stats files (apps/umbra/stats_report.h), and those of their
// denoise have to stay too. But an animation is denoised in parts: a farm runs
// one command per shot, or per range of frames, and a later command may denoise
// some frames again. A file that held only the last command's frames would
// forget the others.
//
// The solution. The file lies in the settings' directory, beside the run
// directories and the movies, and holds one entry per product and frame:
//
//   output/shot010/final/          the settings' directory
//   ├── 1-24/                      a run directory, with frames
//   ├── shot010-beauty.mp4         a movie
//   └── stats.denoise.json         the figures of the denoised frames
//
// `umbra stats` shows it after the frames, and so can any script read it.
// apps/umbra/diagnostics.md describes every field for the people who read
// them.
//
// What the file holds. The schema's version comes first, as in every file of
// figures that umbra writes. Then comes the array of the entries, in the order
// of their products' names, and each product's in the order of its frames, the
// frame of the default time first. An entry holds:
// - the product, as messages name it: its prim's path, or "the implicit
//   product";
// - the frame's time code, null for the default time;
// - the kind of device that denoised it, "cpu" or "gpu";
// - the time of its read, its denoise and its write, in seconds;
// - whether its run had not finished it.
//
//   {"schema":1,"frames":[{"product":"/Render/beauty","frame":1,
//    "device":"cpu","seconds":2.5,"unfinished":false}, ...]}
//
// How a command joins the file. When `umbra denoise` ends, it reads the file,
// and changes the entries of the frames that it took:
//
//   a frame that it denoised            its entry is replaced
//   a frame whose file changed, or      its entry is dropped: its file has no
//   that was gone                       umbraDenoise layer, as when a render
//                                       finished the frame and wrote it again
//   a frame that it did not take        its entry stays
//
// So the file says which frames are denoised, and how, whichever command
// denoised them.
//
// Two commands at once. Each writes its text into a temporary file beside the
// file, whose name holds the number of the process:
// `stats.denoise.json.4242.tmp`. Before it renames the temporary file over the
// file, it reads the file again. If the file is no longer the text that it
// read, another command has written it in the meantime: the command drops its
// temporary file, and reads and joins again. There is no lock file: on a
// network disk, a lock left behind by a command that died would block every
// later command.
//
// The check is not atomic. Two commands that rename in the same instant may
// lose the entries of one. Figures are lost then, never images: the
// umbraDenoise layer in each frame's file says which frames are denoised.
//
// The schema. Its version is 1 while umbra's own version is 0.X.Y, even when a
// field changes (CONTRIBUTING.md, "Formats that outlive a build").

#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/denoise/denoise.h"
#include "umbra/denoise/denoise_plan.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::denoise {

// The name of the file, in the settings' directory.
inline constexpr std::string_view kDenoiseStatsFile = "stats.denoise.json";

// The version of the schema that the file follows. ReadDenoiseStats refuses a
// file of any other.
inline constexpr int kDenoiseStatsSchema = 1;

// The figures of one frame of one product that `umbra denoise` denoised.
struct DenoisedFrame {
  // The product, as messages name it. With the time code, it keys the entry.
  std::string product;
  // The frame's time code. None for the frame of the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The kind of device that denoised it.
  contract::metric::DeviceKind device = contract::metric::DeviceKind::kCpu;
  // The time of its read, its denoise and its write.
  std::chrono::duration<double> time{};
  // Whether its run had finished it when it was denoised.
  FrameState state = FrameState::kFinished;
};

// The entries of `frames` joined with the results of a command, `results`, as
// the file's description says: an entry of a frame that the results hold is
// replaced when the frame was denoised, and dropped otherwise. The others stay.
// The entries are in the file's order.
[[nodiscard]] std::vector<DenoisedFrame> JoinDenoised(
    std::span<const DenoisedFrame> frames,
    std::span<const FrameResult> results);

// The entries of `frames` as a JSON array, in their order. It is the `frames`
// member of the file.
[[nodiscard]] base::bridge::json::Value DenoisedFramesArray(
    std::span<const DenoisedFrame> frames);

// What UpdateDenoiseStats joins into the file.
struct DenoiseStatsUpdate {
  // The settings' directory, which holds the file. It must exist.
  std::filesystem::path settings;
  // The results of the command (DenoiseSummary::results).
  std::span<const FrameResult> results;
  // Runs after the temporary file is written, and before the file is read
  // again to check it. umbra leaves it empty. The tests write the file there,
  // as another command at once would.
  std::function<void()> before_check;
};

// Joins `update` into the file of its settings' directory, as the file's
// description says, and replaces the file through a temporary file. A file
// that changes before the replace is read and joined again, up to 16 times.
// Fails with kUnavailable, naming the file and the cause, when the file cannot
// be read or written, or changes 16 times, and as ReadDenoiseStats does. On
// failure, no temporary file is left.
[[nodiscard]] std::expected<void, base::core::Error> UpdateDenoiseStats(
    const DenoiseStatsUpdate& update);

// Reads the file of the settings' directory `settings`. None when there is no
// file. Fails with kInvalidArgument, naming the file, when it is not JSON, its
// schema is not kDenoiseStatsSchema, or an entry lacks a field or holds one of
// another kind, naming the field. Fails with kUnavailable when the file cannot
// be read.
[[nodiscard]] std::expected<std::optional<std::vector<DenoisedFrame>>,
                            base::core::Error>
ReadDenoiseStats(const std::filesystem::path& settings);

}  // namespace umbra::denoise

UMBRA_ASSUME_NONNULL_END
