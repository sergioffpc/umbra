// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report of `umbra render --stats`, `stats.jsonl` in the run directory
// (include/umbra/resume/run_directory.h): the coordinator's report of each
// frame (include/umbra/coordinator/frame_report.h) as JSON Lines, one JSON
// object per line and one line per frame, written as the frame's report is
// made (docs/adr/0023-phases-are-timed-and-reported.md). This file owns the
// report's schema; the README documents it for its readers.
//
// A line stands alone: besides its frame's figures it carries the schema's
// version and the run's identity (umbra's version and commit, the scene and
// the render settings prim), so that a line cut from the file, or the lines
// of several runs concatenated, still say what they measured. Each render
// node's entry carries its own load of the stage with the first frame it
// rendered. Sizes and counts are integers and times are seconds as
// numbers; a field's name gives its unit (`…_bytes`, `seconds`). Adding a
// field keeps the schema's version; renaming or removing one, or changing
// its type, bumps it.
//
// The line is built and written on the coordinator's thread once the
// frame's report is made, its products written. It reaches the file in one
// write(2), with no buffer in umbra between, so the lines of the frames
// already done survive a render that is interrupted, and a script can read
// the file while the render goes on.

#ifndef UMBRA_APPS_UMBRA_STATS_REPORT_H_
#define UMBRA_APPS_UMBRA_STATS_REPORT_H_

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The name of the report in the run directory.
inline constexpr std::string_view kStatsFile = "stats.jsonl";

// What a render is, the same on each of its lines.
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

// What opening a report does with the lines a file holds already.
enum class ReportStart : std::uint8_t {
  // Drops them: a new run.
  kTruncate,
  // Keeps them, and writes after them: a run resumed from its checkpoint
  // (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), whose frames
  // before it are lines already.
  kAppend,
};

// The open report file of a render, which owns its file descriptor.
class StatsReport {
 public:
  // Opens the file at `path` for writing, created with mode 0644 when
  // missing, and closed on exec; `start` says whether its lines are kept.
  // Fails with kUnavailable, naming the file and the cause, when it cannot
  // be opened.
  [[nodiscard]] static std::expected<StatsReport, core::Error> Open(
      std::string_view path, ReportStart start);

  StatsReport(const StatsReport&) = delete;
  StatsReport& operator=(const StatsReport&) = delete;
  StatsReport(StatsReport&& other) noexcept;
  StatsReport& operator=(StatsReport&& other) noexcept;
  // Closes the file.
  ~StatsReport();

  // Writes the line of the frame `report` reports, of the run `run`. Fails
  // with kUnavailable, naming the file and the cause, when the line cannot
  // be built or written.
  [[nodiscard]] std::expected<void, core::Error> Write(
      const RunIdentity& run, const coordinator::FrameReport& report);

 private:
  // Takes `file`, open for writing on `path`.
  StatsReport(int file, std::string path);

  // The file descriptor, or -1 once moved from.
  int file_ = -1;
  // The file's path, as given, for the errors.
  std::string path_;
};

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_STATS_REPORT_H_
