// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` finds, reads and joins the stats files of a scene's runs.
// What it joins, and what it refuses, is in apps/umbra/stats_files.h.
//
// 1. For each run:
//    a. List the stats files of its directory. A directory that does not exist
//       holds none.
//    b. Parse each file, and check that its schema is umbra's.
//    c. If the run holds a checkpoint, or has fewer files than frames, it has
//       not completed. Note how many files it has.
// 2. Sort the files of all the runs by their frames' time codes. The default
//    time comes first.
// 3. Look at each file and the one after it. In a sorted list, two files of the
//    same frame are neighbors. So two neighbors with the same time code are a
//    frame that two runs hold.

#include "stats_files.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "stats_report.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Find;
using ::umbra::base::bridge::json::Value;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The time code of the frame that `report` reports, or none for the
// default time. The file writes it as an integer when it is whole.
std::optional<base::quantity::TimeCode> TimeCodeOf(const Value& report) {
  const Value* const frame = Find(report, "frame");
  if (frame == nullptr) {
    return std::nullopt;
  }
  if (const auto* const whole = std::get_if<std::uint64_t>(&frame->data())) {
    return base::quantity::TimeCode(static_cast<double>(*whole));
  }
  if (const auto* const negative = std::get_if<std::int64_t>(&frame->data())) {
    return base::quantity::TimeCode(static_cast<double>(*negative));
  }
  if (const auto* const number = std::get_if<double>(&frame->data())) {
    return base::quantity::TimeCode(*number);
  }
  return std::nullopt;
}

// The schema of `report`, or none when it holds none.
std::optional<std::uint64_t> SchemaOf(const Value& report) {
  const Value* const schema = Find(report, "schema");
  const auto* const version =
      schema == nullptr ? nullptr : std::get_if<std::uint64_t>(&schema->data());
  return version == nullptr ? std::nullopt
                            : std::optional<std::uint64_t>(*version);
}

// The time code of a report, to sort by. The default time, which has none,
// sorts first.
std::optional<base::quantity::TimeCode> SortKey(const FrameFile& frame) {
  return TimeCodeOf(frame.report);
}

// Reads the whole of the file at `path`. Fails with kUnavailable, naming
// the file, when it cannot be read.
std::expected<std::string, Error> ReadFile(const std::filesystem::path& path) {
  const std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  if (!file.good() && !file.eof()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("stats: cannot read '{}'", path.string())));
  }
  return std::move(text).str();
}

// Reads and checks the stats file at `path`. Fails with kInvalidArgument,
// naming the file, when it is not JSON, or is of another schema. JSON that is
// not an object has no schema. Fails with kUnavailable when the file cannot be
// read.
std::expected<FrameFile, Error> ReadFrame(const std::filesystem::path& path) {
  const auto text = ReadFile(path);
  if (!text.has_value()) {
    return std::unexpected(text.error());
  }
  auto report = base::bridge::json::Parse(*text);
  if (!report.has_value()) {
    return std::unexpected(Error(report.error().code(),
                                 std::format("stats: '{}' is {}", path.string(),
                                             report.error().message())));
  }
  const std::optional<std::uint64_t> schema = SchemaOf(*report);
  if (schema != static_cast<std::uint64_t>(kStatsSchema)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("stats: '{}' is of schema {}; this umbra reads schema {}",
                    path.string(),
                    schema.has_value() ? std::format("{}", *schema) : "none",
                    kStatsSchema)));
  }
  return FrameFile{.path = path, .report = std::move(*report)};
}

// Whether `name` is the name of a stats file: "stats.json", or
// "stats.<frame>.json".
bool IsStatsFileName(std::string_view name) {
  return name.starts_with("stats.") && name.ends_with(".json");
}

// The stats files of the run directory `directory`, unsorted. Fails with
// kUnavailable when the directory cannot be listed.
std::expected<std::vector<std::filesystem::path>, Error> StatsFilesIn(
    const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::directory_iterator entries(directory, error);
  std::vector<std::filesystem::path> files;
  for (; !error && entries != std::filesystem::directory_iterator();
       entries.increment(error)) {
    if (entries->is_regular_file(error) &&
        IsStatsFileName(entries->path().filename().string())) {
      files.push_back(entries->path());
    }
  }
  if (error) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("stats: cannot list '{}': {}", directory.string(),
                          error.message())));
  }
  return files;
}

// Reads the stats files of `run`, and adds them to `joined.frames`. Counts
// them in `joined.not_completed` when the run holds a checkpoint, or has fewer
// of them than frames. Fails as ReadFrame does, or with kUnavailable when the
// run cannot be listed.
std::expected<void, Error> ReadRun(const RunToJoin& run, JoinedRuns& joined) {
  std::error_code error;
  if (!std::filesystem::exists(run.directory, error)) {
    return {};
  }
  const auto files = StatsFilesIn(run.directory);
  if (!files.has_value()) {
    return std::unexpected(files.error());
  }
  for (const std::filesystem::path& file : *files) {
    auto frame = ReadFrame(file);
    if (!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    joined.frames.push_back(std::move(*frame));
  }
  const base::quantity::FrameCount written(
      static_cast<std::uint32_t>(files->size()));
  if (run.progress == coordinator::directory::RunProgress::kNotCompleted ||
      written < run.frames) {
    joined.not_completed.push_back({
        .name = run.name,
        .written = written,
        .frames = run.frames,
    });
  }
  return {};
}

// The frames that two runs hold: each time code that two neighbors of `frames`
// share. `frames` is sorted by time code.
std::vector<coordinator::directory::FrameHeldTwice> HeldTwice(
    std::span<const FrameFile> frames) {
  std::vector<coordinator::directory::FrameHeldTwice> twice;
  for (const auto& [one, other] : frames | std::views::pairwise) {
    if (SortKey(one) == SortKey(other)) {
      twice.push_back({
          .name = other.path.filename().string(),
          .first = one.path.parent_path(),
          .second = other.path.parent_path(),
      });
    }
  }
  return twice;
}

}  // namespace

std::expected<JoinedRuns, Error> JoinRuns(std::span<const RunToJoin> runs) {
  UMBRA_ASSERT(!runs.empty(),
               "the caller refuses a settings' directory "
               "without a run");
  JoinedRuns joined;
  for (const RunToJoin& run : runs) {
    if (auto read = ReadRun(run, joined); !read.has_value()) {
      return std::unexpected(read.error());
    }
  }
  if (joined.frames.empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("stats: the runs in '{}' hold no stats file; a render "
                    "writes one per frame into its run directory",
                    runs.front().directory.parent_path().string())));
  }
  std::ranges::stable_sort(joined.frames, {}, SortKey);
  if (const auto twice = HeldTwice(joined.frames); !twice.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("stats: frames are in two run directories, so the "
                          "stats would take one of them at random: {}. Delete "
                          "the run directory whose frames do not belong",
                          coordinator::directory::HeldTwiceList(twice))));
  }
  return joined;
}

bool HasStatsFile(const std::filesystem::path& directory) {
  const auto files = StatsFilesIn(directory);
  return files.has_value() && !files->empty();
}

std::string FrameName(const Value& report) {
  const std::optional<base::quantity::TimeCode> frame = TimeCodeOf(report);
  return frame.has_value() ? std::format("{}", *frame) : std::string("default");
}

std::expected<std::size_t, Error> FindFrame(std::span<const FrameFile> frames,
                                            std::string_view name) {
  std::string names;
  std::size_t index = 0;
  for (const FrameFile& frame : frames) {
    const std::string found = FrameName(frame.report);
    if (found == name) {
      return index;
    }
    names += std::format("{}{}", names.empty() ? "" : ", ", found);
    ++index;
  }
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("stats: the run has no frame {}; it has {}", name, names)));
}

}  // namespace umbra::stats
