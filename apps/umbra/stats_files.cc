// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` finds and reads a run's stats files. See
// apps/umbra/stats_files.h.
//
// 1. List the stats files of the run directory, or take the one file given.
// 2. Parse each file, and check that it is an object of umbra's schema.
// 3. Sort the files by their frames' time codes. The default time comes
//    first, though a run holds either it or time codes.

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
#include "umbra/base/quantity/time_code.h"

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
// naming the file, when it is not JSON, not an object, or of another
// schema. Fails with kUnavailable when it cannot be read.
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

// The stats files at `path`: the file itself, or those of the directory.
// Fails with kInvalidArgument when there is none.
std::expected<std::vector<std::filesystem::path>, Error> StatsFilesAt(
    const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::is_directory(path, error)) {
    if (!std::filesystem::exists(path, error)) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("stats: '{}' does not exist", path.string())));
    }
    return std::vector<std::filesystem::path>{path};
  }
  auto files = StatsFilesIn(path);
  if (files.has_value() && files->empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("stats: '{}' holds no stats file; a render writes one "
                    "per frame into its run directory",
                    path.string())));
  }
  return files;
}

}  // namespace

std::expected<std::vector<FrameFile>, Error> ReadStats(
    const std::filesystem::path& path) {
  const auto files = StatsFilesAt(path);
  if (!files.has_value()) {
    return std::unexpected(files.error());
  }
  std::vector<FrameFile> frames;
  frames.reserve(files->size());
  for (const std::filesystem::path& file : *files) {
    auto frame = ReadFrame(file);
    if (!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    frames.push_back(std::move(*frame));
  }
  std::ranges::stable_sort(frames, {}, SortKey);
  return frames;
}

std::optional<std::filesystem::path> StatsPathOf(
    const std::filesystem::path& directory) {
  const auto files = StatsFilesIn(directory);
  if (!files.has_value() || files->empty()) {
    return std::nullopt;
  }
  return files->size() == 1 ? files->front() : directory;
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
