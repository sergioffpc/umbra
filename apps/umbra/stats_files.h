// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stats files of a run, as `umbra stats` reads them
// (docs/adr/0073-umbra-stats-shows-a-runs-report.md). A render writes one
// file per frame into its run directory: `stats.json` for the default time,
// or `stats.<frame>.json` (apps/umbra/stats_report.h). Each holds one JSON
// object of the schema that apps/umbra/stats_report.h owns.
//
// The files are read whole, before anything is shown. A file that is being
// written is a `.tmp` file, which is left out. So a run that is still
// rendering shows the frames it has finished.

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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// One stats file of a run, read.
struct FrameFile {
  // Where the file is.
  std::filesystem::path path;
  // The file's object, as the coordinator node wrote it.
  base::bridge::json::Value report;
};

// Reads the stats files at `path`, a run directory or one stats file. In a
// run directory, it reads `stats.json` and every `stats.<frame>.json`, in
// the order of their frames. It leaves out the temporary files of a write
// in progress. Fails with kInvalidArgument, naming the file, when:
// - `path` holds no stats file;
// - a file is not JSON, or not an object;
// - a file's schema is not the one umbra writes.
// Fails with kUnavailable when a file or the directory cannot be read.
[[nodiscard]] std::expected<std::vector<FrameFile>, base::core::Error>
ReadStats(const std::filesystem::path& path);

// The path that `umbra stats` takes to show the run in `directory`. A run of
// one frame gives its stats file, and a run of several gives `directory`,
// whose totals only it shows. None when `directory` holds no stats file,
// or cannot be read.
[[nodiscard]] std::optional<std::filesystem::path> StatsPathOf(
    const std::filesystem::path& directory);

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
