// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats files of a scene's runs, as `umbra stats` joins them
// (docs/adr/0081-umbra-stats-takes-the-scene.md). A render writes one file
// per frame into its run directory: `stats.json` for the default time, or
// `stats.<frame>.json` (apps/umbra/stats_report.h). Each holds one JSON
// object of the schema that apps/umbra/stats_report.h owns.
//
// `umbra stats` joins the files of every run directory of one settings'
// directory, as `umbra encode` joins their frames. So the tasks of a render
// farm (`1-24/`, `25-48/`) show as one run. `umbra stats` refuses a frame
// that two run directories hold: neither file is more the frame's than the
// other.
//
// The files are read whole, before anything is shown. A file that is being
// written is a `.tmp` file, which is left out. So a run that is still
// rendering shows the frames it has finished. Such a run holds a
// checkpoint, and the totals count the frames it has written.

#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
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
  // Whether the run has completed.
  coordinator::directory::RunProgress progress =
      coordinator::directory::RunProgress::kCompleted;
};

// A run that has not completed, and how far it got.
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
  // The files of every run, in the order of their frames. The default time
  // comes first.
  std::vector<FrameFile> frames;
  // The runs that have not completed, in the order JoinRuns takes them.
  std::vector<RunNotCompleted> not_completed;
};

// Reads the stats files of `runs`, and joins them: `stats.json` and every
// `stats.<frame>.json` of each. It leaves out the temporary files of a
// write in progress. `runs` holds one run at least. Fails with
// kInvalidArgument, naming the file, when:
// - two runs hold a frame of the same time code, naming each such frame
//   and its two run directories;
// - no run holds a stats file;
// - a file is not JSON, or not an object;
// - a file's schema is not the one umbra writes.
// Fails with kUnavailable when a file or a directory cannot be read.
[[nodiscard]] std::expected<JoinedRuns, base::core::Error> JoinRuns(
    std::span<const RunToJoin> runs);

// Whether `directory` holds a stats file. False when it cannot be read.
[[nodiscard]] bool HasStatsFile(const std::filesystem::path& directory);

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
