// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report of `umbra render --stats`, `stats.jsonl` in the run directory
// (include/umbra/resume/run_directory.h): the frame statistics
// (include/umbra/delegate/frame_statistics.h) as JSON Lines, one JSON object
// per line and one line per frame, written as the frame ends
// (docs/adr/0023-phases-are-timed-and-reported.md). This file owns the
// report's schema; the README documents it for its readers.
//
// A line stands alone: besides its frame's figures it carries the schema's
// version, the run's identity (umbra's version and commit, the scene, the
// render settings prim and the devices) and the load of the stage, which
// happens once per render, so that a line cut from the file, or the lines of
// several runs concatenated, still say what they measured and how long the
// render took to reach the frame. Sizes and counts are integers and times
// are seconds as numbers; a field's name gives its unit (`…_bytes`,
// `seconds`). Adding a field keeps the schema's version; renaming or
// removing one, or changing its type, bumps it.
//
// The line is built and written on the host once the frame has ended, its
// products written, never while a device renders. It reaches the file in one
// write(2), with no buffer in umbra between, so the lines of the frames
// already done survive a render that is interrupted, and a script can read
// the file while the render goes on.

#ifndef UMBRA_APPS_UMBRA_STATS_REPORT_H_
#define UMBRA_APPS_UMBRA_STATS_REPORT_H_

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// The name of the report in the run directory.
inline constexpr std::string_view kStatsFile = "stats.jsonl";

// A device of the render, as the report names it.
struct ReportDevice {
  // umbra's name of it ("cpu0", "gpu0").
  std::string name;
  // The hardware behind it: a CPU node's model, a GPU's product name; empty
  // when unknown.
  std::string model;
};

// What a render is, the same on each of its lines: the part of the run's
// identity known before the stage loads. The render settings prim, known
// once a frame has committed, is read from the session.
struct RunIdentity {
  // umbra's version ("0.1.0").
  std::string umbra;
  // The commit umbra was built from, abbreviated, with "-dirty" when its
  // tree had changes; empty when unknown, and written as null then.
  std::string commit;
  // The scene's path, as the command line gave it.
  std::string scene;
  // The devices the render commits to, in their order.
  std::vector<ReportDevice> devices;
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

  // Writes the line of the frame `session` ended last, once its EndFrame has
  // run: `run`, the session's render settings prim, its load and its frame
  // statistics. Fails with kUnavailable, naming the file and the cause, when
  // the line cannot be built or written.
  [[nodiscard]] std::expected<void, core::Error> Write(
      const RunIdentity& run, const delegate::Session& session);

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
