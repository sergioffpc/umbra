// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the run directory is found and made ready.
//
// 1. FramesName writes each time code with std::to_chars in fixed
//    notation and no precision, which gives the shortest decimal that
//    reads back to the same double (C++17's round-trip guarantee), so
//    0.1 is "0.1", not "0.1000000000000000055511151231257827".
//    ParseFramesName reads the name's pieces with std::from_chars, then
//    takes the frames only when FramesName gives that name back, which
//    rejects every other spelling of them ("01", "2.0", "x1") at once.
// 2. RunDirectory joins the root, the scene file's stem, the settings'
//    name and the frames' name.
// 3. CheckFrameTokens looks for "$F" in each name: $F4 and $FF start with
//    it, so one search finds the three tokens.
// 4. CheckRunDirectory and PrepareRunDirectory both look at what the
//    directory holds: missing, empty, or files, whether a run's or a
//    user's. The check only refuses files without --overwrite.
//    PrepareRunDirectory looks again, since time has passed: it creates a
//    missing directory, its parents with it, and with --overwrite lists
//    the entries, then removes each, recursively, and keeps the directory.
// 5. CheckResumable and CompletedRuns look for the checkpoint, the one
//    file that tells a run that has not completed. CompletedRuns lists the
//    settings' directory and keeps the subdirectories whose names are
//    frames' names, sorted by their frames rather than their names, since
//    "100-148" sorts before "25-99" as text.

#include "umbra/resume/run_directory.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/render/render_product.h"

namespace umbra::resume {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// What a run directory holds, as a run sees it.
enum class Contents : std::uint8_t {
  // Nothing: it does not exist.
  kMissing,
  // Nothing: it exists, empty.
  kEmpty,
  // Files of an earlier run, or of a user.
  kFiles,
};

// The error of a run directory umbra cannot use: kUnavailable, "cannot use
// the run directory '<directory>': <reason>".
Error CannotUse(const std::filesystem::path& directory,
                std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot use the run directory '{}': {}",
                      directory.string(), reason)};
}

// Deletes everything in `directory`, which is one, and keeps it. The
// entries are listed first, so that none is deleted while the listing
// reads the directory.
std::expected<void, Error> Empty(const std::filesystem::path& directory) {
  std::error_code error;
  std::vector<std::filesystem::path> entries;
  for (std::filesystem::directory_iterator entry(directory, error), end;
       error == std::error_code() && entry != end; entry.increment(error)) {
    entries.push_back(entry->path());
  }
  if (error != std::error_code()) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  for (const std::filesystem::path& entry : entries) {
    std::filesystem::remove_all(entry, error);
    if (error != std::error_code()) {
      return std::unexpected(
          CannotUse(directory, std::format("cannot delete '{}': {}",
                                           entry.string(), error.message())));
    }
  }
  return {};
}

// What `directory` holds, as a run sees it: nothing (missing or empty), or
// files. Fails with kUnavailable when it cannot be read or is not a
// directory.
std::expected<Contents, Error> ContentsOf(
    const std::filesystem::path& directory) {
  std::error_code error;
  const std::filesystem::file_status status =
      std::filesystem::status(directory, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return Contents::kMissing;
  }
  if (error != std::error_code()) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  if (status.type() != std::filesystem::file_type::directory) {
    return std::unexpected(CannotUse(directory, "it is not a directory"));
  }
  const bool empty = std::filesystem::is_empty(directory, error);
  if (error != std::error_code()) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  return empty ? Contents::kEmpty : Contents::kFiles;
}

// Creates `directory`, which is missing, with its missing parents.
std::expected<void, Error> Create(const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error != std::error_code()) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  return {};
}

// The usage error of a run directory that holds files without --overwrite.
Error HoldsFiles(const std::filesystem::path& directory) {
  return {ErrorCode::kInvalidArgument,
          std::format("render: the run directory '{}' holds the files of an "
                      "earlier run; give --resume to continue it, if it was "
                      "suspended or failed, or --overwrite to delete "
                      "everything in it and render again",
                      directory.string())};
}

// A time code as --frames takes it: the shortest decimal that reads back
// to it, without an exponent; 0 for -0.
std::string TimeCodeText(double time_code) {
  // The longest fixed decimal of a double, 2^1024 and a sign, and more.
  std::array<char, 400> text{};
  const auto [end, error] = std::to_chars(text.begin(), text.end(),
                                          time_code == 0.0 ? 0.0 : time_code,
                                          std::chars_format::fixed);
  return error == std::errc() ? std::string(text.begin(), end) : std::string();
}

// The time code at the start of `name`, as TimeCodeText writes it: an
// optional minus sign, then digits and dots; none when there is none. The
// rest of `name` is left in it.
std::optional<double> TakeTimeCode(std::string_view& name) {
  std::size_t length = name.starts_with('-') ? 1 : 0;
  while (length < name.size() &&
         ((name.at(length) >= '0' && name.at(length) <= '9') ||
          name.at(length) == '.')) {
    ++length;
  }
  double value = 0.0;
  const std::string_view digits = name.substr(0, length);
  const char* const first = std::to_address(digits.begin());
  const char* const last = std::to_address(digits.end());
  const auto [end, error] =
      std::from_chars(first, last, value, std::chars_format::fixed);
  if (length == 0 || error != std::errc() || end != last ||
      !std::isfinite(value)) {
    return std::nullopt;
  }
  name.remove_prefix(length);
  return value;
}

// A run directory of frames, and the frames its name gives.
using RunOfFrames = std::pair<RunFrames, std::filesystem::path>;

// The run directories of frames in `settings`, in the order of their first
// frames, then of their last; none when it does not exist. Fails with
// kUnavailable when it cannot be read.
std::expected<std::vector<RunOfFrames>, Error> RunsOfFrames(
    const std::filesystem::path& settings) {
  std::vector<RunOfFrames> runs;
  std::error_code error;
  if (!std::filesystem::exists(settings, error) && error == std::error_code()) {
    return runs;
  }
  for (std::filesystem::directory_iterator entry(settings, error), end;
       error == std::error_code() && entry != end; entry.increment(error)) {
    const auto frames = ParseFramesName(entry->path().filename().string());
    if (frames.has_value() && entry->is_directory(error)) {
      runs.emplace_back(*frames, entry->path());
    }
  }
  if (error != std::error_code()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("encode: cannot read '{}': {}", settings.string(),
                          error.message())));
  }
  std::ranges::sort(runs, [](const RunOfFrames& one, const RunOfFrames& other) {
    return std::pair(one.first.first, one.first.last) <
           std::pair(other.first.first, other.first.last);
  });
  return runs;
}

}  // namespace

std::string FramesName(const std::optional<RunFrames>& frames) {
  if (!frames.has_value()) {
    return std::string(kDefaultTimeName);
  }
  std::string name =
      TimeCodeText(frames->first) + "-" + TimeCodeText(frames->last);
  if (frames->step != 1.0) {
    name += "x" + TimeCodeText(frames->step);
  }
  return name;
}

std::optional<RunFrames> ParseFramesName(std::string_view name) {
  std::string_view rest = name;
  RunFrames frames;
  const auto first = TakeTimeCode(rest);
  if (!first.has_value() || !rest.starts_with('-')) {
    return std::nullopt;
  }
  rest.remove_prefix(1);
  const auto last = TakeTimeCode(rest);
  if (!last.has_value()) {
    return std::nullopt;
  }
  frames.first = *first;
  frames.last = *last;
  if (rest.starts_with('x')) {
    rest.remove_prefix(1);
    const auto step = TakeTimeCode(rest);
    if (!step.has_value()) {
      return std::nullopt;
    }
    frames.step = *step;
  }
  if (!rest.empty() || frames.first > frames.last || frames.step <= 0.0 ||
      FramesName(frames) != name) {
    return std::nullopt;
  }
  return frames;
}

std::filesystem::path SettingsDirectory(std::string_view root,
                                        std::string_view scene,
                                        std::string_view settings) {
  return std::filesystem::path(root) / std::filesystem::path(scene).stem() /
         settings;
}

std::filesystem::path RunDirectory(std::string_view root,
                                   std::string_view scene,
                                   std::string_view settings,
                                   const std::optional<RunFrames>& frames) {
  return SettingsDirectory(root, scene, settings) / FramesName(frames);
}

std::expected<void, Error> CheckFrameTokens(
    std::span<const render::PlannedProduct> products, std::uint64_t frames) {
  if (frames < 2) {
    return {};
  }
  for (const render::PlannedProduct& product : products) {
    if (!product.name.contains("$F")) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("render: the productName of {}, '{}', has no frame "
                            "token ($F, $F4 or $FF), so each of the {} frames "
                            "would write over the last; add one, or render one "
                            "frame",
                            product.path, product.name, frames)));
    }
  }
  return {};
}

std::expected<void, Error> CheckRunDirectory(
    const std::filesystem::path& directory, Overwrite overwrite) {
  const auto contents = ContentsOf(directory);
  if (!contents.has_value()) {
    return std::unexpected(contents.error());
  }
  if (*contents == Contents::kFiles && overwrite == Overwrite::kNo) {
    return std::unexpected(HoldsFiles(directory));
  }
  return {};
}

std::expected<void, Error> CheckResumable(
    const std::filesystem::path& directory) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(directory / kCheckpointFile, error)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("render: --resume: the run directory '{}' holds no "
                          "checkpoint, so there is no run to resume: it "
                          "completed, was cancelled, or never ran there",
                          directory.string())));
  }
  return {};
}

std::expected<void, Error> PrepareRunDirectory(
    const std::filesystem::path& directory, Overwrite overwrite) {
  const auto contents = ContentsOf(directory);
  if (!contents.has_value()) {
    return std::unexpected(contents.error());
  }
  switch (*contents) {
    case Contents::kMissing:
      return Create(directory);
    case Contents::kEmpty:
      return {};
    case Contents::kFiles:
      if (overwrite == Overwrite::kNo) {
        return std::unexpected(HoldsFiles(directory));
      }
      return Empty(directory);
  }
  return {};
}

std::expected<std::vector<std::filesystem::path>, Error> CompletedRuns(
    const std::filesystem::path& settings, std::string_view root) {
  auto runs = RunsOfFrames(settings);
  if (!runs.has_value()) {
    return std::unexpected(runs.error());
  }
  if (runs->empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: there is no run of frames in '{}'; render "
                          "the scene first, or give the --root it was "
                          "rendered under (now '{}')",
                          settings.string(), root)));
  }
  std::vector<std::filesystem::path> directories;
  for (auto& [frames, directory] : *runs) {
    std::error_code error;
    if (std::filesystem::exists(directory / kCheckpointFile, error)) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("encode: the run in '{}' has not completed: it holds a "
                      "checkpoint, so it is suspended, failed or still "
                      "rendering; continue it with 'umbra render --resume'",
                      directory.string())));
    }
    directories.push_back(std::move(directory));
  }
  return directories;
}

}  // namespace umbra::resume
