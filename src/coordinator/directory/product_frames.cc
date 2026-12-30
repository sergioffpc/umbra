// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the frames of a product are found in the run directories. What they are,
// and what is refused, is in
// include/umbra/coordinator/directory/product_frames.h.
//
// 1. Split the productName at the last `/` before its first token, into the
//    directory and the pattern. The pattern is a list of pieces: text, and
//    tokens.
// 2. List the files of the directory in each run, and keep those that the
//    pattern matches, piece by piece:
//    a. A piece of text matches itself.
//    b. A token matches the digits of a number, after a minus sign if any. $FF
//       also matches a fraction after them.
//    c. When the pattern has a `/` of its own, the token stands in the name of
//       a directory. The directories below are then listed too.
// 3. Gather the frames of all the runs by their path below the directory. The
//    same path from two runs is a frame that both hold, which is refused.
// 4. Work out the frames that each run directory's name gives, and the name
//    of the product's file at each. A name that is not among the frames
//    gathered from that run is a frame that the run lacks, which is refused.

#include "umbra/coordinator/directory/product_frames.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for std::format.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/coordinator/directory/run_directory.h"

namespace umbra::coordinator::directory {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// What a piece of a product's name matches.
enum class Match : std::uint8_t {
  // The piece's text, as it is.
  kText,
  // A frame's whole part, as $F and $F4 expand: digits after an optional
  // minus sign.
  kWhole,
  // A frame, as $FF expands: a whole part, then an optional fraction.
  kFrame,
};

// A piece of a product's name.
struct Piece {
  // What the piece matches.
  Match match = Match::kText;
  // The text of a kText piece.
  std::string text;
};

// What the frame token at the start of `text` matches, and its length. The
// tokens are $FF, $F4 and $F. $F is tried last, since the other two begin with
// it. ExpandFrame does the same. Returns kText and 0 when there is no token.
std::pair<Match, std::size_t> TokenAt(std::string_view text) {
  if (text.starts_with("$FF")) {
    return {Match::kFrame, 3};
  }
  if (text.starts_with("$F4")) {
    return {Match::kWhole, 3};
  }
  if (text.starts_with("$F")) {
    return {Match::kWhole, 2};
  }
  return {Match::kText, 0};
}

// The pieces of the productName `name`: its frame tokens and the text
// between them.
std::vector<Piece> PiecesOf(std::string_view name) {
  std::vector<Piece> pieces;
  std::string text;
  std::size_t index = 0;
  while (index < name.size()) {
    const auto [match, length] = TokenAt(name.substr(index));
    if (match == Match::kText) {
      text += name.at(index);
      ++index;
      continue;
    }
    if (!text.empty()) {
      pieces.push_back(
          {.match = Match::kText, .text = std::exchange(text, {})});
    }
    pieces.push_back({.match = match, .text = {}});
    index += length;
  }
  if (!text.empty()) {
    pieces.push_back({.match = Match::kText, .text = std::move(text)});
  }
  return pieces;
}

// Whether `letter` is a decimal digit.
bool IsDigit(char letter) { return letter >= '0' && letter <= '9'; }

// The position in `text` after the digits at `position`.
std::size_t SkipDigits(std::string_view text, std::size_t position) {
  while (position < text.size() && IsDigit(text.at(position))) {
    ++position;
  }
  return position;
}

// The position in `text` after the token `match` matches a frame at
// `position`. A frame is an optional minus sign and digits, and for kFrame
// an optional fraction. Returns none when no digit is there.
std::optional<std::size_t> SkipNumber(Match match, std::string_view text,
                                      std::size_t position) {
  if (position < text.size() && text.at(position) == '-') {
    ++position;
  }
  const std::size_t digits = SkipDigits(text, position);
  if (digits == position) {
    return std::nullopt;
  }
  if (match == Match::kFrame && digits + 1 < text.size() &&
      text.at(digits) == '.' && IsDigit(text.at(digits + 1))) {
    return SkipDigits(text, digits + 1);
  }
  return digits;
}

// The position in `text` after `piece` matches at `position`, or none.
std::optional<std::size_t> SkipPiece(const Piece& piece, std::string_view text,
                                     std::size_t position) {
  if (piece.match != Match::kText) {
    return SkipNumber(piece.match, text, position);
  }
  if (!text.substr(position).starts_with(piece.text)) {
    return std::nullopt;
  }
  return position + piece.text.size();
}

// Whether `text` is a name that `pieces` give for some frame: each piece
// matches where the one before ended, and the last ends with `text`.
bool IsFrameName(const std::vector<Piece>& pieces, std::string_view text) {
  std::size_t position = 0;
  for (const Piece& piece : pieces) {
    const auto next = SkipPiece(piece, text, position);
    if (!next.has_value()) {
      return false;
    }
    position = *next;
  }
  return position == text.size();
}

// The paths of the files below `frames.directory` that `frames.pattern`
// matches. `pieces` are the pattern's pieces. Returns none when the directory
// does not exist. Fails with kUnavailable when the directory cannot be read.
std::expected<std::vector<std::string>, Error> FindFrames(
    const FrameFiles& frames, const std::vector<Piece>& pieces) {
  std::vector<std::string> found;
  std::error_code error;
  if (!std::filesystem::is_directory(frames.directory, error)) {
    return found;
  }
  const auto keep = [&](const std::filesystem::directory_entry& entry) {
    if (entry.is_regular_file(error) &&
        IsFrameName(pieces, entry.path()
                                .lexically_relative(frames.directory)
                                .generic_string())) {
      found.push_back(entry.path().string());
    }
  };
  if (frames.pattern.contains('/')) {
    for (std::filesystem::recursive_directory_iterator
             entry(frames.directory, error),
         end;
         error == std::error_code() && entry != end; entry.increment(error)) {
      keep(*entry);
    }
  } else {
    for (std::filesystem::directory_iterator entry(frames.directory, error),
         end;
         error == std::error_code() && entry != end; entry.increment(error)) {
      keep(*entry);
    }
  }
  if (error != std::error_code()) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("encode: cannot read '{}': {}",
                          frames.directory.string(), error.message())));
  }
  return found;
}

// The usage error for the frames `twice` of `product`, found in two run
// directories.
Error FoundTwice(std::string_view product,
                 std::span<const FrameHeldTwice> twice) {
  return {ErrorCode::kInvalidArgument,
          std::format("encode: {} has frames in two run directories, so the "
                      "movie would take one of them at random: {}. Delete the "
                      "run directory whose frames do not belong in the movie",
                      product, HeldTwiceList(twice))};
}

// The frames of a product gathered from the run directories.
struct Gathered {
  // Each frame's name below its run's directory, mapped to that directory.
  std::map<std::string, std::filesystem::path> frames;
  // The directories that hold any of its frames, in the runs' order.
  std::vector<std::filesystem::path> directories;
  // The frames two run directories hold.
  std::vector<FrameHeldTwice> twice;

  // Adds the frame `name`, found in `directory`. Notes the frame in `twice`
  // instead when another directory holds it already.
  void Add(std::string name, const std::filesystem::path& directory) {
    const auto [kept, added] = frames.try_emplace(name, directory);
    if (!added) {
      twice.push_back({
          .name = std::move(name),
          .first = kept->second,
          .second = directory,
      });
    }
  }
};

// Adds to `gathered` the frames of the productName `pattern` in each of `runs`.
// `pieces` are the pieces of its part below the directory. Fails with
// kUnavailable when a directory cannot be read.
std::expected<void, Error> Gather(std::string_view pattern,
                                  const std::vector<Piece>& pieces,
                                  std::span<const FoundRun> runs,
                                  Gathered& gathered) {
  for (const FoundRun& run : runs) {
    const FrameFiles frames = FrameFilesOf(pattern, run.directory);
    auto files = FindFrames(frames, pieces);
    if (!files.has_value()) {
      return std::unexpected(files.error());
    }
    if (!files->empty()) {
      gathered.directories.push_back(frames.directory);
    }
    for (const std::string& file : *files) {
      gathered.Add(std::filesystem::path(file)
                       .lexically_relative(frames.directory)
                       .generic_string(),
                   frames.directory);
    }
  }
  return {};
}

// The path of the frame of `product` at `time_code`, below the directory that
// is the same for all its frames, as the render wrote it. `pattern` is the
// part of the productName below that directory.
std::string FrameFileName(const FramedProduct& product,
                          std::string_view pattern,
                          std::optional<base::quantity::TimeCode> time_code) {
  return product.scene.has_value()
             ? contract::product::ImplicitProductFile(*product.scene, time_code)
             : contract::product::ExpandFrame(pattern, time_code);
}

// What to do about a frame that `run` lacks. A run with a checkpoint goes on
// from it. Any other has to be deleted to render again.
std::string AdviceForMissing(const FoundRun& run) {
  if (!run.checkpoints.empty()) {
    return "The run has a checkpoint: running its render command again goes on "
           "with it";
  }
  return std::format(
      "The run may have been killed or cancelled, may still render, or may be "
      "older than the product. If it ended too soon, {}",
      RemoveToRenderAgain(run.directory));
}

// Whether `run` holds the checkpoint of the frame at `time_code`.
bool HasCheckpoint(const FoundRun& run,
                   std::optional<base::quantity::TimeCode> time_code) {
  const std::string name = CheckpointFileName(time_code);
  return std::ranges::any_of(run.checkpoints,
                             [&](const std::filesystem::path& checkpoint) {
                               return checkpoint.filename() == name;
                             });
}

// Checks that `gathered` holds, from the directory of `run`, every frame of
// `product` that the directory's name gives. It stops at the first that is
// missing. Returns how many of those frames are not finished: `run` holds
// their checkpoint. Fails with kInvalidArgument, naming the run directory and
// the missing frame.
std::expected<base::quantity::FrameCount, Error> CheckEveryFrame(
    const FramedProduct& product, const FoundRun& run,
    const Gathered& gathered) {
  base::quantity::FrameCount unfinished;
  if (!run.frames.has_value()) {
    return unfinished;
  }
  const auto frames = Frames::Of(
      {.start = run.frames->first, .end = run.frames->last}, run.frames->step);
  if (!frames.has_value()) {
    return std::unexpected(
        Error(frames.error().code(),
              std::format("encode: '{}' names {}", run.directory.string(),
                          frames.error().message())));
  }
  const FrameFiles files = FrameFilesOf(product.pattern, run.directory);
  for (base::quantity::FrameIndex index;
       index.Value() < frames->count().Value(); ++index) {
    const std::optional<base::quantity::TimeCode> time_code = frames->At(index);
    const std::string name = FrameFileName(product, files.pattern, time_code);
    const auto found = gathered.frames.find(name);
    if (found == gathered.frames.end() || found->second != files.directory) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("encode: the run in '{}' lacks frame {} of {}, "
                            "'{}'. {}",
                            run.directory.string(),
                            time_code.value_or(base::quantity::TimeCode()),
                            product.name, name, AdviceForMissing(run))));
    }
    if (HasCheckpoint(run, time_code)) {
      unfinished += base::quantity::FrameCount(1);
    }
  }
  return unfinished;
}

// Checks the frames `gathered` of `product` from `runs`, in `settings`.
// `pattern` is the part of the productName below the directory that is the same
// for all its frames. Returns how many of them are not finished, as
// CheckEveryFrame counts them. Fails with kInvalidArgument when there are no
// frames, when two runs hold the same frame, and as CheckEveryFrame does.
std::expected<base::quantity::FrameCount, Error> CheckGathered(
    const FramedProduct& product, const std::filesystem::path& settings,
    std::string_view pattern, std::span<const FoundRun> runs,
    const Gathered& gathered) {
  if (!gathered.twice.empty()) {
    return std::unexpected(FoundTwice(product.name, gathered.twice));
  }
  if (gathered.frames.empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("encode: {} has no frames in the run directories of '{}': "
                    "no file is named '{}' for any frame, from frame {} in "
                    "'{}' on. Was it renamed since the run? Or the run may "
                    "have been killed, or may still render its first frame",
                    product.name, settings.string(), pattern,
                    runs.front().frames.value_or(RunFrames{}).first,
                    runs.front().directory.string())));
  }
  base::quantity::FrameCount unfinished;
  for (const FoundRun& run : runs) {
    const auto checked = CheckEveryFrame(product, run, gathered);
    if (!checked.has_value()) {
      return std::unexpected(checked.error());
    }
    unfinished += *checked;
  }
  return unfinished;
}

}  // namespace

std::optional<FramedProduct> FramedProductOf(
    const contract::product::PlannedProduct& product) {
  if (!product.name.contains("$F")) {
    return std::nullopt;
  }
  return FramedProduct{
      .name = product.path,
      .pattern =
          std::filesystem::path(product.name).lexically_normal().string(),
      .scene = std::nullopt,
  };
}

FramedProduct ImplicitFramedProduct(std::string_view scene) {
  return {
      .name = "the implicit product",
      .pattern = std::format("{}.$FF.exr",
                             std::filesystem::path(scene).stem().string()),
      .scene = std::string(scene),
  };
}

FrameFiles FrameFilesOf(std::string_view name,
                        const std::filesystem::path& run) {
  const std::size_t token = name.find("$F");
  const std::size_t slash = name.rfind('/', token);
  if (slash == std::string_view::npos) {
    return {.directory = run, .pattern = std::string(name)};
  }
  return {
      .directory = run / name.substr(0, slash),
      .pattern = std::string(name.substr(slash + 1)),
  };
}

std::string WithoutFrameTokens(std::string_view name) {
  std::string text;
  for (const Piece& piece : PiecesOf(name)) {
    text += piece.text;
  }
  return text;
}

std::expected<ProductFrames, Error> FindProductFrames(
    const FramedProduct& product, const std::filesystem::path& settings,
    std::span<const FoundRun> runs) {
  UMBRA_ASSERT(!runs.empty(), "the frames of no run are searched for");
  const FrameFiles below = FrameFilesOf(product.pattern, settings);
  Gathered gathered;
  if (auto added =
          Gather(product.pattern, PiecesOf(below.pattern), runs, gathered);
      !added.has_value()) {
    return std::unexpected(added.error());
  }
  const auto unfinished =
      CheckGathered(product, settings, below.pattern, runs, gathered);
  if (!unfinished.has_value()) {
    return std::unexpected(unfinished.error());
  }
  ProductFrames found{
      .frames = {},
      .directories = std::move(gathered.directories),
      .unfinished = *unfinished,
  };
  found.frames.reserve(gathered.frames.size());
  for (const auto& [name, directory] : gathered.frames) {
    found.frames.push_back((directory / name).string());
  }
  return found;
}

}  // namespace umbra::coordinator::directory
