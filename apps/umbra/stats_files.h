// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats files of a scene's runs, read and joined for `umbra stats`
// (docs/adr/0081-umbra-stats-takes-the-scene.md).
//
// The problem. A render writes one stats file per frame into its run directory:
// `stats.<frame>.json`, or `stats.json` for the default time, that of a scene
// without animation (apps/umbra/stats_report.h). A render farm splits an
// animation into tasks, and each task has a run directory of its own
// (include/umbra/coordinator/directory/run_directory.h). So the figures of one
// animation lie in many files of many directories. The user asks about the
// scene, and wants one answer.
//
// The solution. `umbra stats` reads every stats file of every run directory of
// one scene and settings, and puts them in one list, in the order of their
// frames:
//
//   1-24/    stats.0001.json ... stats.0024.json ──┐
//                                                  ├──▶ frames 1 to 48
//   25-48/   stats.0025.json ... stats.0048.json ──┘
//
// A frame in two run directories. Runs of frames 1 to 24 and 24 to 48 both hold
// frame 24. umbra cannot know which of the two files is meant, so it refuses,
// and names the frame and both directories.
//
// A run that has not completed. Its finished frames count like any others, and
// its name is shown with how many it has written, such as 12 of 24. umbra knows
// such a run by either of two signs: its directory holds a checkpoint, or fewer
// stats files than the frames that its name gives. The second sign finds a run
// that was killed before its first checkpoint.
//
// A file that is being written. A render writes a stats file under a name that
// ends in `.tmp`, and renames it once it is whole. JoinRuns leaves the `.tmp`
// files out, so it never reads half a file. It reads everything before anything
// is shown.

#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/directory/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// One stats file of a run, read.
struct FrameFile {
  // Where the file is.
  std::filesystem::path path;
  // The file's object, as the coordinator node wrote it.
  base::bridge::json::Value report;
};

// A run directory whose stats files `umbra stats` joins.
struct RunToJoin {
  // The run directory.
  std::filesystem::path directory;
  // The run directory's name: "25-48", or "default".
  std::string name;
  // How many frames the run renders.
  base::quantity::FrameCount frames;
  // Whether the run has completed, as far as its checkpoint tells.
  coordinator::directory::RunProgress progress =
      coordinator::directory::RunProgress::kCompleted;
};

// A run that has not completed, and how far it got. It holds a checkpoint, or
// lacks a stats file.
struct RunNotCompleted {
  // The run directory's name: "25-48".
  std::string name;
  // How many of its frames have a stats file.
  base::quantity::FrameCount written;
  // How many frames the run renders.
  base::quantity::FrameCount frames;
};

// The stats files of several runs, joined.
struct JoinedRuns {
  // The files of every run, in the order of their frames' time codes. The
  // default time comes first.
  std::vector<FrameFile> frames;
  // The runs that have not completed, in the order JoinRuns takes them.
  std::vector<RunNotCompleted> not_completed;
};

// Reads the stats files of `runs`, and joins them: `stats.json` and every
// `stats.<frame>.json` of each. A run whose directory does not exist holds
// none. `runs` holds one run at least. Fails with kInvalidArgument when:
// - two runs hold a frame of the same time code. The error names each such
//   frame's file and its two run directories;
// - no run holds a stats file. The error names the settings' directory, which
//   holds the run directories;
// - a file is not JSON, or its schema is not the one umbra writes. The error
//   names the file.
// Fails with kUnavailable when a file or a directory cannot be read.
[[nodiscard]] std::expected<JoinedRuns, base::core::Error> JoinRuns(
    std::span<const RunToJoin> runs);

// Whether `directory` holds a stats file. False when it cannot be read.
[[nodiscard]] bool HasStatsFile(const std::filesystem::path& directory);

// The time code of the frame that `report` reports, or none for the default
// time. The file writes it as an integer when it is whole.
[[nodiscard]] std::optional<base::quantity::TimeCode> TimeCodeOf(
    const base::bridge::json::Value& report);

// The name of the frame that `report` reports: its time code, such as
// "1001" or "12.5", or "default" for the default time.
[[nodiscard]] std::string FrameName(const base::bridge::json::Value& report);

// The index in `frames` of the frame whose name is `name`, as FrameName
// gives it. Fails with kInvalidArgument, naming the frames there are, when
// none is.
[[nodiscard]] std::expected<std::size_t, base::core::Error> FindFrame(
    std::span<const FrameFile> frames, std::string_view name);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
