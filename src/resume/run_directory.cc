// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the run directory is found and made ready.
//
// 1. RunDirectory joins the root, the scene file's stem and the settings'
//    name.
// 2. CheckFrameTokens looks for "$F" in each name: $F4 and $FF start with
//    it, so one search finds the three tokens.
// 3. CheckRunDirectory and PrepareRunDirectory both look at what the
//    directory holds: missing, empty, or files, whether a run's or a
//    user's. The check only refuses files without --overwrite.
//    PrepareRunDirectory looks again, since time has passed: it creates a
//    missing directory, its parents with it, and with --overwrite lists
//    the entries, then removes each, recursively, and keeps the directory.
// 4. CheckResumable and CheckCompletedRun look for the checkpoint, the
//    one file that tells a run that has not completed.

#include "umbra/resume/run_directory.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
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

}  // namespace

std::filesystem::path RunDirectory(std::string_view root,
                                   std::string_view scene,
                                   std::string_view settings) {
  return std::filesystem::path(root) / std::filesystem::path(scene).stem() /
         settings;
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

std::expected<void, Error> CheckCompletedRun(
    const std::filesystem::path& directory, std::string_view root) {
  std::error_code error;
  const std::filesystem::file_status status =
      std::filesystem::status(directory, error);
  if (status.type() == std::filesystem::file_type::not_found) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("encode: there is no run directory '{}'; render the scene "
                    "first, or give the --root it was rendered under (now "
                    "'{}')",
                    directory.string(), root)));
  }
  if (error != std::error_code() ||
      status.type() != std::filesystem::file_type::directory) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("encode: cannot use the run directory '{}': {}",
                    directory.string(),
                    error != std::error_code() ? error.message()
                                               : "it is not a directory")));
  }
  if (std::filesystem::exists(directory / kCheckpointFile, error)) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("encode: the run in '{}' has not completed: it holds a "
                    "checkpoint, so it is suspended, failed or still "
                    "rendering; continue it with 'umbra render --resume'",
                    directory.string())));
  }
  return {};
}

}  // namespace umbra::resume
