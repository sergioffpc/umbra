// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the movies of a scene's runs are planned. What a planned movie is, and
// what is refused, is in apps/umbra/movies.h.
//
// 1. Split the productName of each product at the last `/` before its first
//    token:
//
//      color/beauty.$F4.exr   ──▶   color   and   beauty.$F4.exr
//                                   directory     pattern
//
//    a. The directory is the same for every frame. Inside a run directory, it
//       is where the frames are. Inside the settings' directory, it is where
//       the movie goes. An absolute productName gives the same directory in
//       both.
//    b. The pattern is a list of pieces: text, and tokens.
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
// 5. Name the movie after the pattern. Two products with the same movie are
//    refused.
// 6. Once every movie is planned, check that none exists. The error names all
//    that do, so that the user deletes them at once.

#include "movies.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "frames.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/outputs.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::coordinator::directory::FoundRun;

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
std::optional<std::size_t> SkipFrame(Match match, std::string_view text,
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
    return SkipFrame(piece.match, text, position);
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

// Where a product's frames are: the directory that is the same for all of them,
// and the pattern of their paths below it.
struct FrameFiles {
  // The directory, resolved against the run directory.
  std::filesystem::path directory;
  // The pattern, with '/' between its directories when it has any.
  std::string pattern;
};

// Where the frames of the productName `name` are in the run directory
// `run`. `name` holds a frame token. With the settings' directory as `run`, the
// result's directory is where the movie goes.
FrameFiles FilesOf(std::string_view name, const std::filesystem::path& run) {
  const std::size_t token = name.find("$F");
  const std::size_t slash = name.rfind('/', token);
  if (slash == std::string_view::npos) {
    return {.directory = run, .pattern = std::string(name)};
  }
  // Appending an absolute path to a directory gives the absolute path.
  return {
      .directory = run / name.substr(0, slash),
      .pattern = std::string(name.substr(slash + 1)),
  };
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

// Whether `letter` separates a frame token from the rest of a file's name.
bool IsSeparator(char letter) {
  return letter == '.' || letter == '_' || letter == '-' || letter == ' ';
}

// The name of the movie of the frames that `pattern` matches, for the
// product `product`. It is the pattern's file name without its extension, its
// frame tokens and the separators then left at its two ends, and with ".mp4".
// Separators in the middle stay: "beauty.$F4.v2.exr" gives "beauty..v2.mp4".
// When nothing is left, the last element of the product's path stands for the
// name.
std::string MovieName(std::string_view pattern, std::string_view product) {
  const std::string file_name =
      std::filesystem::path(pattern).filename().replace_extension().string();
  std::string stem;
  for (const Piece& piece : PiecesOf(file_name)) {
    stem += piece.text;
  }
  while (!stem.empty() && IsSeparator(stem.back())) {
    stem.pop_back();
  }
  std::size_t first = 0;
  while (first < stem.size() && IsSeparator(stem.at(first))) {
    ++first;
  }
  stem.erase(0, first);
  if (stem.empty()) {
    stem = std::string(product.substr(product.rfind('/') + 1));
  }
  return stem + ".mp4";
}

// A product with a frame token, as PlanMovies sees it.
struct Product {
  // The product's prim path, or "the implicit product".
  std::string name;
  // The product's productName, with its tokens unexpanded.
  std::string pattern;
  // The layer its movie shows by default; see PlannedMovie::layer.
  std::string layer;
  // The scene's file, when umbra names the product's files after it: the
  // implicit product. None for a product of the settings.
  std::optional<std::string> scene;
};

// The layer that the movie of a product with `vars` shows by default. It is
// the first denoised var, else the first color var, else none.
std::string DefaultLayer(
    std::span<const render::frontend::session::PlannedVar> vars) {
  for (const auto source : {
           render::frontend::delegate::RenderVarSource::kDenoisedColor,
           render::frontend::delegate::RenderVarSource::kColor,
       }) {
    const auto found =
        std::ranges::find(vars, std::optional(source),
                          &render::frontend::session::PlannedVar::source);
    if (found != vars.end()) {
      return found->name;
    }
  }
  return {};
}

// The products of `plan` that have a frame token, for a run of `scene`. The
// implicit product of settings without products, `<scene>.<frame>.exr`, has
// one. Warns of each product without one.
std::vector<Product> ProductsWithFrames(
    const render::frontend::session::RenderPlan& plan, std::string_view scene) {
  std::vector<Product> products;
  if (plan.products.empty()) {
    // The implicit product's frame is $F4 with the fraction kept, which $FF
    // matches.
    products.push_back({
        .name = "the implicit product",
        .pattern = std::format("{}.$FF.exr",
                               std::filesystem::path(scene).stem().string()),
        .layer = "color",
        .scene = std::string(scene),
    });
  }
  for (const render::frontend::session::PlannedProduct& product :
       plan.products) {
    if (!product.name.contains("$F")) {
      UMBRA_LOG_WARNING(kCore,
                        "encode: the productName of {}, '{}', has no frame "
                        "token, so its run has one image of it: one image "
                        "makes no movie, and it is left out",
                        product.path, product.name);
      continue;
    }
    products.push_back({
        .name = product.path,
        .pattern = product.name,
        .layer = DefaultLayer(product.vars),
        .scene = std::nullopt,
    });
  }
  return products;
}

// The usage error for the frames `twice` of `product`, found in two run
// directories.
Error FoundTwice(
    std::string_view product,
    std::span<const coordinator::directory::FrameHeldTwice> twice) {
  return {ErrorCode::kInvalidArgument,
          std::format("encode: {} has frames in two run directories, so the "
                      "movie would take one of them at random: {}. Delete the "
                      "run directory whose frames do not belong in the movie",
                      product, coordinator::directory::HeldTwiceList(twice))};
}

// The frames of a product gathered from the run directories.
struct Gathered {
  // Each frame's name below its run's directory, mapped to that directory.
  std::map<std::string, std::filesystem::path> frames;
  // The directories that hold any of its frames, in the runs' order.
  std::vector<std::filesystem::path> directories;
  // The frames two run directories hold.
  std::vector<coordinator::directory::FrameHeldTwice> twice;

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
// `pieces` are the pieces of its part below the directory. An absolute
// productName gives every run the same directory. Its frames are gathered once,
// since a second time would find each of them twice. Fails with kUnavailable
// when a directory cannot be read.
std::expected<void, Error> Gather(std::string_view pattern,
                                  const std::vector<Piece>& pieces,
                                  std::span<const FoundRun> runs,
                                  Gathered& gathered) {
  for (const FoundRun& run : runs) {
    const FrameFiles frames = FilesOf(pattern, run.directory);
    if (std::ranges::contains(gathered.directories, frames.directory)) {
      continue;
    }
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
std::string FrameFileName(const Product& product, std::string_view pattern,
                          std::optional<base::quantity::TimeCode> time_code) {
  return product.scene.has_value()
             ? contract::product::ImplicitProductFile(*product.scene, time_code)
             : contract::product::ExpandFrame(pattern, time_code);
}

// Checks that `gathered` holds, from the directory of `run`, every frame of
// `product` that the directory's name gives. It stops at the first that is
// missing. Fails with kInvalidArgument, naming the run directory and that
// frame.
std::expected<void, Error> CheckEveryFrame(const Product& product,
                                           const FoundRun& run,
                                           const Gathered& gathered) {
  if (!run.frames.has_value()) {
    return {};
  }
  const auto frames = Frames::Of(
      {.start = run.frames->first, .end = run.frames->last}, run.frames->step);
  if (!frames.has_value()) {
    return std::unexpected(
        Error(frames.error().code(),
              std::format("encode: '{}' names {}", run.directory.string(),
                          frames.error().message())));
  }
  const FrameFiles files = FilesOf(product.pattern, run.directory);
  for (std::uint64_t index = 0; index < frames->count(); ++index) {
    const std::optional<base::quantity::TimeCode> time_code = frames->At(index);
    const std::string name = FrameFileName(product, files.pattern, time_code);
    const auto found = gathered.frames.find(name);
    if (found == gathered.frames.end() || found->second != files.directory) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format(
              "encode: the run in '{}' lacks frame {} of {}, '{}'. The run may "
              "have been killed or cancelled, may still render, or may be "
              "older than the product. If it ended too soon, {}",
              run.directory.string(),
              time_code.value_or(base::quantity::TimeCode()), product.name,
              name,
              coordinator::directory::RemoveToRenderAgain(run.directory))));
    }
  }
  return {};
}

// Checks the frames `gathered` of `product` from `runs`, in `settings`.
// `pattern` is the part of the productName below the directory that is the same
// for all its frames. Fails with kInvalidArgument when there are no frames,
// when two runs hold the same frame, and as CheckEveryFrame does.
std::expected<void, Error> CheckGathered(const Product& product,
                                         const std::filesystem::path& settings,
                                         std::string_view pattern,
                                         std::span<const FoundRun> runs,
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
                    runs.front()
                        .frames.value_or(coordinator::directory::RunFrames{})
                        .first,
                    runs.front().directory.string())));
  }
  for (const FoundRun& run : runs) {
    if (auto checked = CheckEveryFrame(product, run, gathered);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// Plans the movie of `product` in `settings`, beside the directories of `runs`
// that hold its frames. Fails with kInvalidArgument when the product has no
// frames, when two runs hold the same frame, or when a run lacks a frame that
// its directory's name gives. Fails with kUnavailable when a directory cannot
// be read.
std::expected<PlannedMovie, Error> PlanMovie(
    const Product& product, const std::filesystem::path& settings,
    std::span<const FoundRun> runs) {
  const FrameFiles movie = FilesOf(product.pattern, settings);
  Gathered gathered;
  if (auto added =
          Gather(product.pattern, PiecesOf(movie.pattern), runs, gathered);
      !added.has_value()) {
    return std::unexpected(added.error());
  }
  if (auto checked =
          CheckGathered(product, settings, movie.pattern, runs, gathered);
      !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  std::vector<std::string> frames;
  frames.reserve(gathered.frames.size());
  for (const auto& [name, directory] : gathered.frames) {
    frames.push_back((directory / name).string());
  }
  return PlannedMovie{
      .product = product.name,
      .file = movie.directory / MovieName(movie.pattern, product.name),
      .frames = std::move(frames),
      .directories = std::move(gathered.directories),
      .layer = product.layer,
  };
}

// Checks that `movie` shares its file with none of `planned`.
std::expected<void, Error> CheckMovieFile(
    const PlannedMovie& movie, const std::vector<PlannedMovie>& planned) {
  for (const PlannedMovie& other : planned) {
    if (other.file == movie.file) {
      return std::unexpected(Error(
          ErrorCode::kInvalidArgument,
          std::format("encode: {} and {} would both make '{}'; give their "
                      "productNames different file names",
                      other.product, movie.product, movie.file.string())));
    }
  }
  return {};
}

// Checks that none of `movies` exists, since a movie is never replaced.
// Fails with kInvalidArgument, naming every movie that exists and saying to
// remove it in coordinator::directory::RemoveToEncodeAgain's words. Fails with
// kUnavailable when a movie's file cannot be checked.
std::expected<void, Error> CheckNoMovieExists(
    const std::vector<PlannedMovie>& movies) {
  std::vector<std::filesystem::path> existing;
  for (const PlannedMovie& movie : movies) {
    std::error_code error;
    const bool exists = std::filesystem::exists(movie.file, error);
    if (error != std::error_code()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("encode: cannot check '{}': {}",
                            movie.file.string(), error.message())));
    }
    if (exists) {
      existing.push_back(movie.file);
    }
  }
  if (existing.empty()) {
    return {};
  }
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format("encode: umbra never replaces a movie; {}",
                  coordinator::directory::RemoveToEncodeAgain(existing))));
}

}  // namespace

std::expected<std::vector<PlannedMovie>, Error> PlanMovies(
    const render::frontend::session::RenderPlan& plan, std::string_view scene,
    const std::filesystem::path& settings, std::span<const FoundRun> runs) {
  const std::vector<Product> products = ProductsWithFrames(plan, scene);
  if (products.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: no product of the settings '{}' has a frame "
                          "token, so there is no movie to make",
                          plan.settings)));
  }
  std::vector<PlannedMovie> movies;
  for (const Product& product : products) {
    auto movie = PlanMovie(product, settings, runs);
    if (!movie.has_value()) {
      return std::unexpected(movie.error());
    }
    if (auto checked = CheckMovieFile(*movie, movies); !checked.has_value()) {
      return std::unexpected(checked.error());
    }
    movies.push_back(std::move(*movie));
  }
  if (auto checked = CheckNoMovieExists(movies); !checked.has_value()) {
    return std::unexpected(checked.error());
  }
  return movies;
}

}  // namespace umbra
