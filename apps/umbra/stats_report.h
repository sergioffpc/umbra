// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats report: the file of figures that every `umbra render` writes for
// each frame (docs/adr/0023-phases-are-timed-and-reported.md). This file owns
// what the file is, how it is named and how it is written.
//
// The problem. The render of a frame is over, and the user asks why it took so
// long. umbra measured it: the time of each phase, the memory, the rays, the
// waits (include/umbra/coordinator/run/frame_report.h). The log shows a
// summary, but the log scrolls away, and a script cannot read it. The figures
// have to stay, in a form that a program reads.
//
// The solution. The coordinator node, which directs the render, writes the
// figures of each frame as one JSON object, into a file beside the frame's
// images:
//
//   output/shot010/final/1-24/
//   ├── beauty.0012.exr
//   ├── stats.0012.json
//   └── ...
//
// `umbra stats` reads these files (apps/umbra/stats_view.h), and so can any
// script. apps/umbra/diagnostics.md describes every field for the people who
// read them.
//
// The name. The number is the one that umbra puts into the names of its own
// files: `0012` for time code 12, and `0012.5` for 12.5 (FrameNumber in
// include/umbra/contract/product/outputs.h). So the two files of a frame sort
// to the same place. A run of the default time, that of a scene without
// animation, writes `stats.json`.
//
// A file stands alone. People copy these files elsewhere, and put those of
// several runs together. So each file also says what it measured: the version
// and the commit of umbra, the scene, and the render settings. A render node
// loads the stage once, before its first frame, so its load is in the file of
// that frame.
//
// Units. A size or a count is an integer, and a time is a number of seconds.
// The name of the field says which: `peak_rss_bytes`, `render_seconds`.
//
// The schema. The schema is the set of fields and what each means. Its version
// is the first member of the file, so that a program can refuse a file it does
// not understand. The version is 1 while umbra's own version is 0.X.Y, even
// when a field changes (CONTRIBUTING.md, "Formats that outlive a build").
//
// Half a file. A run may be killed at any moment, also while it writes. A
// program that then read the file would find half an object. So the file is
// written in two steps:
//
// 1. The whole text goes into a temporary file beside it,
//    `stats.0012.json.tmp`.
// 2. The temporary file is renamed to `stats.0012.json`. The kernel replaces a
//    name in one step (rename(2)).
//
// Whoever opens `stats.0012.json` finds either all of it or none. A run that is
// killed while it writes leaves the `.tmp` file at most.
//
// A loss of power is another matter. umbra does not wait for the disk to have
// the file, as it does for the images
// (include/umbra/base/bridge/oiio/oiio.h). So a loss of power soon after the
// write may leave the name without the content, or no file. The figures of one
// frame are then lost. A resumed run does not need them, but the programs that
// read the files do:
//
// - `umbra stats` refuses a file without content;
// - penumbra, the render farm manager, takes a run for completed only when
//   every frame has its file.
//
// A frame reported again. A crash may come just after a frame is finished,
// while its checkpoint is still there. The run then goes on with that frame
// from the checkpoint (include/umbra/coordinator/checkpoint/checkpoint.h). The
// new file of the frame replaces the old one, and the other frames keep theirs.
// Two tasks of a render farm never write the same file, because each has a run
// directory of its own.

#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/run/frame_report.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The version of the schema that the files follow. `umbra stats` refuses a file
// of any other.
inline constexpr int kStatsSchema = 1;

// What a run renders, and with which umbra. It is the same in the file of each
// of the run's frames.
struct RunIdentity {
  // The build of umbra that renders the run
  // (include/umbra/base/core/build.h). The file holds two things of it:
  // - its version, such as "0.1.0";
  // - its commit, abbreviated as base::core::Abbreviated does. The commit ends
  //   with "-dirty" when umbra was built from changed files. It is null when
  //   unknown.
  base::core::Build build;
  // The build type of that umbra, such as "Release"
  // (include/umbra/base/core/build_info.h). A Debug build renders many times
  // slower than a Release one, so the figures mean little without it.
  std::string build_type;
  // The scene's path, as the command line gave it.
  std::string scene;
  // The path of the RenderSettings prim that the run renders with.
  std::string settings;
};

// The name of the report file of the frame at `time_code`, such as
// "stats.0012.json" or "stats.0012.5.json". With no time code, the frame is
// at the default time, and the name is "stats.json".
[[nodiscard]] std::string StatsFileName(
    std::optional<base::quantity::TimeCode> time_code);

// The report of a run. It writes each frame's file in the run directory.
class StatsReport {
 public:
  // The report of the run whose run directory is `directory`. The directory
  // must exist.
  explicit StatsReport(std::filesystem::path directory)
      : directory_(std::move(directory)) {}

  // Writes the file of the frame that `report` reports, of the run `run`.
  // It replaces that frame's file if there is one. Fails, naming the file
  // and the cause, when the file cannot be built or written. A file that
  // cannot be written fails with kUnavailable. A file that cannot be built
  // keeps the serializer's error code. On failure, no temporary file is
  // left.
  [[nodiscard]] std::expected<void, base::core::Error> Write(
      const RunIdentity& run,
      const coordinator::run::FrameReport& report) const;

 private:
  // The run directory, where each frame's file goes.
  std::filesystem::path directory_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
