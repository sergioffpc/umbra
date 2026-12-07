// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats report every `umbra render` writes: one file per frame,
// `stats.<frame>.json` in the run directory
// (include/umbra/resume/run_directory.h), beside the frame's images, each
// the coordinator's report of its frame
// (include/umbra/coordinator/frame_report.h) as one JSON object, written as
// the frame's report is made (docs/adr/0023-phases-are-timed-and-reported.md).
// `<frame>` is the number the frame's files carry, `0012` or `0012.5` (see
// FrameNumber in include/umbra/render/outputs.h), so that `stats.0012.json`
// sorts beside `beauty.0012.exr`; a run of the default time alone writes
// `stats.json`. This file owns the report's schema; the README documents it
// for its readers.
//
// A file stands alone: besides its frame's figures it carries the schema's
// version and the run's identity (umbra's version and commit, the scene and
// the render settings prim), so that a file copied out of its run directory,
// or the files of several runs gathered, still say what they measured. Each
// render node's entry carries its own load of the stage with the first
// frame it rendered. Sizes and counts are integers and times are seconds
// as numbers; a field's name gives its unit (`…_bytes`, `seconds`). Adding
// a field keeps the schema's version; renaming or removing one, or changing
// its type or where it is, bumps it.
//
// A frame's file is built and written on the coordinator's thread once the
// frame's report is made, its products written. It is written whole to a
// temporary file beside it, `stats.<frame>.json.tmp`, then renamed over its
// name: rename(2) replaces a name in one step, so no reader ever finds half
// a frame under a frame's name, even of a run killed while it writes, which
// leaves at most the temporary file; and rendering a frame again, as a resumed
// run does with the frame it was suspended in, replaces that frame's file
// alone. The render farm tasks that share a root never share a file, since
// each writes in a run directory of its own.

#ifndef UMBRA_APPS_UMBRA_STATS_REPORT_H_
#define UMBRA_APPS_UMBRA_STATS_REPORT_H_

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// What a render is, the same in each of its frames' files.
struct RunIdentity {
  // umbra's version ("0.1.0").
  std::string umbra;
  // The commit umbra was built from, abbreviated, with "-dirty" when its
  // tree had changes; empty when unknown, and written as null then.
  std::string commit;
  // The scene's path, as the command line gave it.
  std::string scene;
  // The path of the RenderSettings prim it renders with.
  std::string settings;
};

// The name of the report of `frame`, or of the default time for none:
// "stats.0012.json", "stats.0012.5.json", or "stats.json".
[[nodiscard]] std::string StatsFileName(std::optional<double> frame);

// The report of a render, which writes each frame's file in its run
// directory.
class StatsReport {
 public:
  // The report of a run whose run directory is `directory`, which exists.
  explicit StatsReport(std::filesystem::path directory)
      : directory_(std::move(directory)) {}

  // Writes the file of the frame `report` reports, of the run `run`,
  // replacing the file of that frame if there is one. Fails with
  // kUnavailable, naming the file and the cause, when it cannot be built
  // or written; the frame then has no file, and no temporary file is left.
  [[nodiscard]] std::expected<void, core::Error> Write(
      const RunIdentity& run, const coordinator::FrameReport& report) const;

 private:
  // The run directory, where each frame's file goes.
  std::filesystem::path directory_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_STATS_REPORT_H_
