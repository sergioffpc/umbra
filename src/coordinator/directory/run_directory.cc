// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra names, finds, classifies and creates run directories.
// include/umbra/coordinator/directory/run_directory.h explains what they are.
//
// How a run directory gets its name:
// 1. FramesName writes the first and the last time code, and the step when it
//    is not 1. A computer cannot hold most decimals exactly. The double
//    closest to 0.1 is 0.1000000000000000055..., and a name with all those
//    digits would be of no use to anyone. So FramesName asks std::to_chars for
//    the shortest decimal that reads back to the same double. For that double
//    it is "0.1".
// 2. RunDirectory joins the root, the scene file's name without its extension,
//    the settings' name and the frames' name.
//
// How a name is read back. ParseFramesName reads the numbers out of the name.
// Then it gives them to FramesName, and compares the result with the name it
// was given. For "01-24", it reads 1 and 24. FramesName writes them as "1-24",
// which is not "01-24", so the name is refused. That one comparison rejects
// every other spelling, such as "2.0" or "x1".
//
// How a run directory is classified. ClassifyRunDirectory asks these questions
// in turn, and stops at the first that settles it:
// 1. Does the path exist? If not, the run starts.
// 2. Is it a directory? If not, the run is refused.
// 3. Is it empty? If so, the run starts.
// 4. Does it hold a checkpoint? If so, the run resumes, whatever lies beside
//    the checkpoint. If not, the run is refused.
//
// How the runs of a settings' directory are listed. RunsIn goes through the
// directory, and keeps the subdirectories that have a run directory's name. It
// sorts them by their time codes, and not by their names. As text, "100-148"
// comes before "25-99", because 1 comes before 2. CompletedRuns then takes the
// runs of frames, and refuses if one of them holds a checkpoint.
//
// How two frames with one file name are found. A run of one frame passes at
// once. Otherwise CheckFrameTokens takes the products in turn:
// 1. It looks for "$F" in the product's name. The tokens $F4 and $FF start with
//    "$F" too, so one search finds all three. A name without a token is
//    refused here, with an error that says to add one.
// 2. It works out the file name at each frame, with the function that names the
//    file when the frame renders. It keeps the names in a table, each with its
//    time code. A name that is already in the table belongs to two frames, and
//    the table gives the time code of the earlier one.
// Without products, step 2 alone checks the image that umbra names after the
// scene.
//
// Source:
// - ISO/IEC 14882, "Programming languages — C++", working draft,
//   https://eel.is/c++draft/charconv.to.chars; section [charconv.to.chars],
//   the shortest text that std::from_chars reads back to the same value.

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
#include <unordered_map>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/outputs.h"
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
  // Room for the longest text, and more. The longest are numbers very close to
  // zero, which have hundreds of zeros after the point. They take up to 324
  // digits after it, so 327 characters with "-0." in front.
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

// The most frames held twice that HeldTwiceList names. It counts the
// others.
constexpr std::size_t kTwiceListed = 10;

// Whether the run directory `directory` holds a checkpoint. Any entry of the
// checkpoint's name counts as one. A directory that cannot be searched counts
// as one without a checkpoint.
RunProgress ProgressOf(const std::filesystem::path& directory) {
  std::error_code error;
  return std::filesystem::exists(directory / kCheckpointFile, error)
             ? RunProgress::kNotCompleted
             : RunProgress::kCompleted;
}

// Whether `one` comes before `other` in the order of RunsIn: the default time
// first, then by the first time code, then by the last.
bool IsBefore(const FoundRun& one, const FoundRun& other) {
  if (!one.frames.has_value() || !other.frames.has_value()) {
    return !one.frames.has_value() && other.frames.has_value();
  }
  return std::pair(one.frames->first, one.frames->last) <
         std::pair(other.frames->first, other.frames->last);
}

// The run in the entry `entry` of a settings' directory, or none when the
// entry is not a run directory.
std::optional<FoundRun> RunOf(const std::filesystem::directory_entry& entry,
                              std::error_code& error) {
  const std::string name = entry.path().filename().string();
  const auto frames = ParseFramesName(name);
  if ((!frames.has_value() && name != kDefaultTimeName) ||
      !entry.is_directory(error)) {
    return std::nullopt;
  }
  return FoundRun{
      .frames = frames,
      .directory = entry.path(),
      .progress = ProgressOf(entry.path()),
  };
}

// A file name that two frames of a run give.
struct SharedName {
  // The file name: "beauty.0001.exr".
  std::string file;
  // The time code of the earlier frame.
  base::quantity::TimeCode first;
  // The time code of the later frame.
  base::quantity::TimeCode second;
};

// The first file name that two of the frames at `time_codes` give, or none when
// every frame has a name of its own. `file_at` gives the file name of the frame
// at a time code.
template <typename FileAt>
std::optional<SharedName> FindSharedName(
    std::span<const std::optional<base::quantity::TimeCode>> time_codes,
    const FileAt& file_at) {
  // The names so far, each with the time code of its frame. The default time
  // counts as 0.
  std::unordered_map<std::string, base::quantity::TimeCode> names;
  for (const std::optional<base::quantity::TimeCode> time_code : time_codes) {
    const base::quantity::TimeCode second =
        time_code.value_or(base::quantity::TimeCode());
    const auto [named, added] = names.try_emplace(file_at(time_code), second);
    if (!added) {
      return SharedName{
          .file = named->first,
          .first = named->second,
          .second = second,
      };
    }
  }
  return std::nullopt;
}

// Checks that `product` has a frame token, and that the frames at `time_codes`,
// two or more, each give it a file name of its own. CheckFrameTokens says how
// it fails.
std::expected<void, Error> CheckProduct(
    const contract::product::PlannedProduct& product,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes) {
  if (!product.name.contains("$F")) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("render: the productName of {}, '{}', has no frame "
                          "token ($F, $F4 or $FF), so each of the {} frames "
                          "would write over the last; add one, or render one "
                          "frame",
                          product.path, product.name, time_codes.size())));
  }
  const auto shared = FindSharedName(
      time_codes,
      [&product](std::optional<base::quantity::TimeCode> time_code) {
        return contract::product::ExpandFrame(product.name, time_code);
      });
  if (shared.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("render: the productName of {}, '{}', gives the frames {} "
                    "and {} the same file, '{}', so the later would write over "
                    "the earlier; use $FF, which keeps the fraction, or a "
                    "larger step",
                    product.path, product.name, shared->first, shared->second,
                    shared->file)));
  }
  return {};
}

// Checks that the frames at `time_codes` each give a file name of its own to
// the implicit product of the scene file `scene`. CheckFrameTokens says how it
// fails.
std::expected<void, Error> CheckImplicitProduct(
    std::string_view scene,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes) {
  const auto shared = FindSharedName(
      time_codes, [scene](std::optional<base::quantity::TimeCode> time_code) {
        return contract::product::ImplicitProductFile(scene, time_code);
      });
  if (shared.has_value()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("render: the settings name no product, and the image that "
                    "umbra names after the scene has the same file, '{}', at "
                    "the frames {} and {}, so the later would write over the "
                    "earlier; add a product whose productName has $FF, which "
                    "keeps the fraction, or use a larger step",
                    shared->file, shared->first, shared->second)));
  }
  return {};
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
    std::string_view scene,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes) {
  if (time_codes.size() < 2) {
    return {};
  }
  if (products.empty()) {
    return CheckImplicitProduct(scene, time_codes);
  }
  for (const contract::product::PlannedProduct& product : products) {
    if (auto checked = CheckProduct(product, time_codes);
        !checked.has_value()) {
      return checked;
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
  // A missing checkpoint sets `error` too, and is refused below. Any other
  // failure leaves open whether there is a checkpoint. The error then says why
  // the directory cannot be used, and not that it has no checkpoint.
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

std::expected<std::vector<FoundRun>, Error> RunsIn(
    const std::filesystem::path& settings) {
  std::vector<FoundRun> runs;
  std::error_code error;
  if (!std::filesystem::exists(settings, error) && error == std::error_code()) {
    return runs;
  }
  for (std::filesystem::directory_iterator entry(settings, error), end;
       error == std::error_code() && entry != end; entry.increment(error)) {
    if (auto run = RunOf(*entry, error); run.has_value()) {
      runs.push_back(std::move(*run));
    }
  }
  if (error != std::error_code()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot read '{}': {}", settings.string(),
                          error.message())));
  }
  std::ranges::sort(runs, IsBefore);
  return runs;
}

std::string RenderFirst(std::string_view render, std::string_view root) {
  return std::format(
      "render the scene first, with '{}', or give the --root it was rendered "
      "under (now '{}')",
      render, root);
}

std::string HeldTwiceList(std::span<const FrameHeldTwice> twice) {
  std::string list;
  for (const auto& [name, first, second] :
       twice.first(std::min(twice.size(), kTwiceListed))) {
    list += std::format("{}'{}' in '{}' and '{}'", list.empty() ? "" : "; ",
                        name, first.string(), second.string());
  }
  if (twice.size() > kTwiceListed) {
    list += std::format("; and {} more", twice.size() - kTwiceListed);
  }
  return list;
}

std::expected<std::vector<std::filesystem::path>, Error> CompletedRuns(
    const std::filesystem::path& settings, std::string_view root,
    std::string_view render) {
  const auto runs = RunsIn(settings);
  if (!runs.has_value()) {
    return std::unexpected(
        Error(runs.error().code(),
              std::format("encode: {}", runs.error().message())));
  }
  std::vector<std::filesystem::path> directories;
  for (const FoundRun& run : *runs) {
    if (!run.frames.has_value()) {
      continue;
    }
    if (run.progress == RunProgress::kNotCompleted) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("encode: the run in '{}' has not completed: it holds a "
                      "checkpoint, so it is suspended, failed or still "
                      "rendering; continue it with 'umbra render'",
                      run.directory.string())));
    }
    directories.push_back(run.directory);
  }
  if (directories.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: there is no run of frames in '{}'; {}",
                          settings.string(), RenderFirst(render, root))));
  }
  return directories;
}

}  // namespace umbra::coordinator::directory
