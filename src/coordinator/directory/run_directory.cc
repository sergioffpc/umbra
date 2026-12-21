// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra finds, classifies and creates the run directory.
//
// 1. Name the frames.
//    a. FramesName writes each time code with std::to_chars, in fixed
//       notation and with no precision. That gives the shortest decimal
//       that reads back to the same double, by C++17's round-trip
//       guarantee. So 0.1 is "0.1", and not
//       "0.1000000000000000055511151231257827".
//    b. ParseFramesName reads the name's pieces with std::from_chars. It
//       takes the frames only when FramesName gives the same name back. That
//       one test rejects every other spelling: "01", "2.0", "x1".
// 2. RunDirectory joins the root, the scene file's stem, the settings' name
//    and the frames' name.
// 3. CheckFrameTokens looks for "$F" in each name. $F4 and $FF start with
//    "$F", so one search finds all three tokens.
// 4. ClassifyRunDirectory looks at what the directory holds: nothing, a
//    checkpoint, or other files, whether a run's or a user's. A missing
//    directory reads as empty. A checkpoint wins over anything beside it,
//    including the frames written before it.
// 5. ClassifyRunDirectory and CompletedRuns look for the checkpoint. The
//    checkpoint is the one file that marks a run that has not completed.
// 6. CompletedRuns lists the settings' directory. It keeps the
//    subdirectories whose names are frames' names. It sorts them by their
//    frames rather than their names, since "100-148" sorts before "25-99"
//    as text.

#include "umbra/coordinator/directory/run_directory.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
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

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The error for a run directory umbra cannot use. The error is
// kUnavailable: "cannot use the run directory '<directory>': <reason>".
Error CannotUse(const std::filesystem::path& directory,
                std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot use the run directory '{}': {}",
                      directory.string(), reason)};
}

// `value`, the number of a time code or of a step, as --frames takes it:
// the shortest decimal that reads back to it, without an exponent. -0 gives
// 0.
std::string DecimalText(double value) {
  // Room for the longest fixed decimal of a double, 2¹⁰²⁴ with a sign, and
  // more.
  std::array<char, 400> text{};
  const auto [end, error] =
      std::to_chars(text.begin(), text.end(), value == 0.0 ? 0.0 : value,
                    std::chars_format::fixed);
  return error == std::errc() ? std::string(text.begin(), end) : std::string();
}

// The number at the start of `name`, as DecimalText writes it: an optional
// minus sign, then digits and dots. Returns none when `name` does not start
// with one. The number is taken off `name`, and the rest is left.
std::optional<double> TakeDecimal(std::string_view& name) {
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
// frames, then of their last. The list is empty when `settings` does not
// exist. Fails with kUnavailable when `settings` cannot be read.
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
  // A run directory's name holds its time codes and its step as bare
  // numbers.
  std::string name = DecimalText(frames->first.Value()) + "-" +
                     DecimalText(frames->last.Value());
  if (frames->step != base::quantity::TimeCodeInterval(1.0)) {
    name += "x" + DecimalText(frames->step.Value());
  }
  return name;
}

std::optional<RunFrames> ParseFramesName(std::string_view name) {
  std::string_view rest = name;
  RunFrames frames;
  const auto first = TakeDecimal(rest);
  if (!first.has_value() || !rest.starts_with('-')) {
    return std::nullopt;
  }
  rest.remove_prefix(1);
  const auto last = TakeDecimal(rest);
  if (!last.has_value()) {
    return std::nullopt;
  }
  frames.first = base::quantity::TimeCode(*first);
  frames.last = base::quantity::TimeCode(*last);
  if (rest.starts_with('x')) {
    rest.remove_prefix(1);
    const auto step = TakeDecimal(rest);
    if (!step.has_value()) {
      return std::nullopt;
    }
    frames.step = base::quantity::TimeCodeInterval(*step);
  }
  if (!rest.empty() || frames.first > frames.last ||
      frames.step <= base::quantity::TimeCodeInterval() ||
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
    std::span<const contract::product::PlannedProduct> products,
    base::quantity::FrameCount frames) {
  if (frames < base::quantity::FrameCount(2)) {
    return {};
  }
  for (const contract::product::PlannedProduct& product : products) {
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

std::string RemoveToRenderAgain(const std::filesystem::path& directory) {
  return std::format("remove '{}' to render again", directory.string());
}

std::string RemoveToEncodeAgain(std::span<const std::filesystem::path> movies) {
  std::string named;
  for (const std::filesystem::path& movie : movies) {
    named += std::format("{}'{}'", named.empty() ? "" : ", ", movie.string());
  }
  return std::format("remove {} to encode {} again", named,
                     movies.size() == 1 ? "it" : "them");
}

std::expected<RunDirectoryState, Error> ClassifyRunDirectory(
    const std::filesystem::path& directory) {
  std::error_code error;
  const std::filesystem::file_status status =
      std::filesystem::status(directory, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return RunDirectoryState::kEmpty;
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
  if (empty) {
    return RunDirectoryState::kEmpty;
  }
  const std::filesystem::file_status checkpoint =
      std::filesystem::status(directory / kCheckpointFile, error);
  if (checkpoint.type() == std::filesystem::file_type::regular) {
    return RunDirectoryState::kResumable;
  }
  // A missing checkpoint sets `error` too. Any other failure is the
  // directory's, and not a sign that the directory holds no checkpoint.
  if (error != std::error_code() &&
      checkpoint.type() != std::filesystem::file_type::not_found) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("render: the run directory '{}' holds files but no "
                  "checkpoint, so there is no run to resume: the run there "
                  "completed, was cancelled or ended before its first "
                  "checkpoint, or the files are not umbra's; {}",
                  directory.string(), RemoveToRenderAgain(directory))));
}

std::expected<void, Error> CreateRunDirectory(
    const std::filesystem::path& directory) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error != std::error_code()) {
    return std::unexpected(CannotUse(directory, error.message()));
  }
  return {};
}

std::expected<std::vector<std::filesystem::path>, Error> CompletedRuns(
    const std::filesystem::path& settings, std::string_view root,
    std::string_view render) {
  auto runs = RunsOfFrames(settings);
  if (!runs.has_value()) {
    return std::unexpected(runs.error());
  }
  if (runs->empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: there is no run of frames in '{}'; render "
                          "the scene first, with '{}', or give the --root it "
                          "was rendered under (now '{}')",
                          settings.string(), render, root)));
  }
  std::vector<std::filesystem::path> directories;
  for (auto& [frames, directory] : *runs) {
    std::error_code error;
    if (std::filesystem::exists(directory / kCheckpointFile, error)) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("encode: the run in '{}' has not completed: it holds a "
                      "checkpoint, so it is suspended, failed or still "
                      "rendering; continue it with 'umbra render'",
                      directory.string())));
    }
    directories.push_back(std::move(directory));
  }
  return directories;
}

}  // namespace umbra::coordinator::directory
