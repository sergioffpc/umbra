// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats report that every `umbra render` writes
// (docs/adr/0023-phases-are-timed-and-reported.md). It is one file per
// frame, `stats.<frame>.json`, in the run directory beside the frame's
// images (include/umbra/coordinator/directory/run_directory.h). Each file holds
// the coordinator node's report of its frame as one JSON object
// (include/umbra/coordinator/run/frame_report.h). The file is written when the
// frame's report is made.
//
// `<frame>` is the number that the frame's files carry, such as `0012` or
// `0012.5` (see FrameNumber in include/umbra/contract/product/outputs.h). So
// `stats.0012.json` sorts beside `beauty.0012.exr`. A run of the default
// time alone writes `stats.json`. This file owns the report's schema.
// apps/umbra/diagnostics.md documents the schema for its readers.
//
// A file stands alone. Besides its frame's figures, it holds the schema's
// version and the run's identity: umbra's version and commit, the scene,
// and the render settings prim. A file copied out of its run directory then
// still says what it measured, and so do the files of several runs put
// together. Each render node's entry holds its own load of the stage, with
// the first frame that the render node rendered.
//
// Sizes and counts are integers, and times are seconds, as numbers. A
// field's name gives its unit (`…_bytes`, `seconds`). The schema's version
// is 1 while umbra's version is 0.X.Y. A change to a field, even a breaking
// one, keeps it (CONTRIBUTING.md, "Formats that outlive a build").
//
// The coordinator node's thread builds and writes a frame's file once the
// frame's report is made and its products are written:
// 1. The file is written whole to a temporary file beside it,
//    `stats.<frame>.json.tmp`.
// 2. The temporary file is renamed over the file's name. rename(2) replaces
//    a name in one step.
// So no reader ever finds half a frame under a frame's name. A run killed
// while it writes leaves at most the temporary file. Rendering a frame
// again replaces only that frame's file, as a resumed run does with the
// frame it was suspended in. The render farm tasks that share a root never
// share a file, because each writes in its own run directory.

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

// The version of the schema that the files follow. apps/umbra/diagnostics.md
// documents the schema.
inline constexpr int kStatsSchema = 1;

// What a run is. It is the same in the file of each of the run's frames.
struct RunIdentity {
  // The build of umbra that renders the run
  // (include/umbra/base/core/build.h). The file holds its version whole, such
  // as "0.1.0", and its commit abbreviated, as base::core::Abbreviated gives
  // it. The commit ends with "-dirty" when the built tree has changes. It
  // is written as null when unknown.
  base::core::Build build;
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
