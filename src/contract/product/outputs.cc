// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the files of the render products are named and checked.
//
// 1. ExpandFrame goes through the name once, left to right. At each character,
//    it looks for the longest token first: $FF, then $F4, then $F. So $FF is
//    never read as $F followed by an F.
// 2. FrameNumber, for ImplicitProductFile, pads the time code's whole part
//    to 4 characters. It keeps the fraction as the text of the time code gives
//    it (include/umbra/base/quantity/time_code.h). That text has no exponent,
//    so the fraction is what follows its point.
// 3. CheckInRunDirectory normalizes the path as text, so "a/../b" becomes "b".
//    What then still starts with ".." leads out of the directory.
// 4. PrepareOutput checks the extension and creates the missing
//    directories. It refuses a file that is a directory.
// 5. PrepareOutput asks access(2) whether the process may write the file, if
//    the file exists. Otherwise it asks whether the process may create a
//    file in its directory. Nothing is written, so a failed render leaves no
//    empty file.

#include "umbra/contract/product/outputs.h"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::contract::product {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// `time_code` without its fraction, toward zero: 12 for 12.5. An integer has
// no negative zero, but a double does. So the result keeps the sign of a time
// code between -1 and 0: -0.5 gives -0, whose text is "-0". The time code -0 is
// 0 itself, and gives 0.
base::quantity::TimeCode WholeFrame(base::quantity::TimeCode time_code) {
  if (time_code == base::quantity::TimeCode()) {
    return {};
  }
  return base::quantity::TimeCode(std::trunc(time_code.Value()));
}

// The error for a file that cannot be written: kUnavailable, with the
// message "cannot write '<file>': <reason>".
Error CannotWrite(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write '{}': {}", file, reason)};
}

// Whether `file` ends in .exr, in any case.
bool HasExrExtension(const std::filesystem::path& file) {
  std::string extension = file.extension().string();
  std::ranges::transform(extension, extension.begin(),
                         [](unsigned char letter) {
                           return static_cast<char>(std::tolower(letter));
                         });
  return extension == ".exr";
}

// Whether the process may access `path` with `mode`, W_OK or W_OK | X_OK
// (access(2)). When it may not, gives the reason, from errno.
std::expected<void, std::string> Accessible(const std::filesystem::path& path,
                                            int mode) {
  if (access(path.c_str(), mode) != 0) {
    return std::unexpected(std::generic_category().message(errno));
  }
  return {};
}

}  // namespace

std::string ExpandFrame(std::string_view product_name,
                        std::optional<base::quantity::TimeCode> time_code) {
  const base::quantity::TimeCode value =
      time_code.value_or(base::quantity::TimeCode());
  std::string expanded;
  for (std::size_t index = 0; index < product_name.size(); ++index) {
    const std::string_view rest = product_name.substr(index);
    if (rest.starts_with("$FF")) {
      expanded += base::quantity::DecimalText(value);
      index += 2;
    } else if (rest.starts_with("$F4")) {
      expanded += std::format("{:04.0f}", WholeFrame(value));
      index += 2;
    } else if (rest.starts_with("$F")) {
      expanded += std::format("{:.0f}", WholeFrame(value));
      index += 1;
    } else {
      expanded += rest.front();
    }
  }
  return expanded;
}

std::string FrameNumber(base::quantity::TimeCode time_code) {
  const std::string text = base::quantity::DecimalText(time_code);
  const std::size_t point = text.find('.');
  const std::string fraction =
      point == std::string::npos ? std::string() : text.substr(point);
  return std::format("{:04.0f}{}", WholeFrame(time_code), fraction);
}

std::string ImplicitProductFile(
    std::string_view scene_path,
    std::optional<base::quantity::TimeCode> time_code) {
  const std::string stem = std::filesystem::path(scene_path).stem().string();
  if (!time_code.has_value()) {
    return stem + ".exr";
  }
  return std::format("{}.{}.exr", stem, FrameNumber(*time_code));
}

std::expected<void, Error> CheckInRunDirectory(std::string_view product,
                                               std::string_view name) {
  const std::filesystem::path path =
      std::filesystem::path(name).lexically_normal();
  if (path.is_relative() && (path.empty() || *path.begin() != "..")) {
    return {};
  }
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("the productName of {}, '{}', leads out of the run "
                  "directory, which holds every image of a run; make it a "
                  "relative path that stays inside, and choose where the run "
                  "directories go with --root",
                  product, name)));
}

std::string InDirectory(std::string_view directory, std::string_view file) {
  return (std::filesystem::path(directory) /
          std::filesystem::path(file).lexically_normal())
      .string();
}

std::expected<void, Error> PrepareOutput(std::string_view file) {
  const std::filesystem::path path(file);
  if (!HasExrExtension(path)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("cannot write '{}': umbra writes EXR files only "
                          "(.exr)",
                          file)));
  }
  const std::filesystem::path directory =
      path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error != std::error_code()) {
    return std::unexpected(CannotWrite(file, error.message()));
  }
  if (std::filesystem::is_directory(path, error)) {
    return std::unexpected(CannotWrite(file, "it is a directory"));
  }
  const bool exists = std::filesystem::exists(path, error);
  // Creating a file takes writing and searching its directory.
  const auto writable =
      exists ? Accessible(path, W_OK) : Accessible(directory, W_OK | X_OK);
  if (!writable.has_value()) {
    return std::unexpected(CannotWrite(file, writable.error()));
  }
  return {};
}

}  // namespace umbra::contract::product
