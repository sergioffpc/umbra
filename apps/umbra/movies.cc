// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the movies of a run are found.
//
// 1. For each product, PlanMovies splits its productName where it stops
//    being fixed: the directories before the first frame token, resolved
//    against each run directory, are where its frames are, and resolved
//    against the settings' directory, where its movie is; the rest is a
//    pattern, literal text and frame tokens.
// 2. It lists each run's directory, recursively only when the pattern has
//    directories of its own, and keeps the files the pattern matches: a
//    frame token matches an optional minus sign and digits, and $FF a
//    fraction after them. A file's path below its run's directory is its
//    frame's name, which the pattern gives one frame alone, so two runs
//    holding the same name hold the same frame. An absolute productName
//    gives every run the same directory, which is listed once.
// 3. It names the movie after the pattern's file name, without its
//    extension, its tokens and the separators around them, and checks that
//    no two products share one. Once every movie is planned, it checks that
//    none exists, naming each one that does: a movie is never replaced.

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

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"

namespace umbra {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// What a piece of a product's name matches.
enum class Match : std::uint8_t {
  // Its text, as it is.
  kText,
  // A frame's whole part, as $F and $F4 expand: digits, after an optional
  // minus sign.
  kWhole,
  // A frame, as $FF expands: a whole part, then an optional fraction.
  kFrame,
};

// A piece of a product's name.
struct Piece {
  // What it matches.
  Match match = Match::kText;
  // The text of a kText piece.
  std::string text;
};

// The frame token at the start of `text`, and its length: $FF, $F4 or $F,
// longest first, as ExpandFrame matches them; kText and 0 for none.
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

// The pieces of `name`, a productName: its frame tokens and the text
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

// The position in `text` after the frame `match`, a token, matches at
// `position`: an optional minus sign and digits, and for kFrame an optional
// fraction; none when no digit is there.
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

// Whether `text` is a name `pieces` give for some frame.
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

// Where a product's frames are: the directory where its name stops being
// fixed, and the pattern of their paths below it.
struct Frames {
  // The directory, resolved against the run directory.
  std::filesystem::path directory;
  // The pattern, with '/' between its directories, if it has any.
  std::string pattern;
};

// Where the frames of `name`, a productName with a frame token, are in
// `run`, a run directory, or where its movie is in a settings' directory.
Frames FramesOf(std::string_view name, const std::filesystem::path& run) {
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

// The files below `frames.directory` that `frames.pattern` matches, `pieces`
// its pieces; none when the directory does not exist. Fails with
// kUnavailable when it cannot be read.
std::expected<std::vector<std::string>, Error> FindFrames(
    const Frames& frames, const std::vector<Piece>& pieces) {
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

// The name of the movie of the frames `pattern` matches, a product's
// `product`: the pattern's file name without its extension, its frame
// tokens and the separators at its ends, or the last element of the
// product's path when nothing is left, then ".mp4".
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
  // Its prim's path, or "the implicit product".
  std::string name;
  // Its productName, its tokens unexpanded.
  std::string pattern;
  // The layer its movie shows by default; see PlannedMovie::layer.
  std::string layer;
};

// The layer the movie of a product of `vars` shows by default: its first
// denoised var, else its first color var, else none.
std::string DefaultLayer(std::span<const delegate::PlannedVar> vars) {
  for (const auto source : {
           delegate::RenderVarSource::kDenoisedColor,
           delegate::RenderVarSource::kColor,
       }) {
    const auto found = std::ranges::find(vars, std::optional(source),
                                         &delegate::PlannedVar::source);
    if (found != vars.end()) {
      return found->name;
    }
  }
  return {};
}

// The products of `plan` with a frame token, for a run of `scene`: the
// implicit product of settings without products, `<scene>.<frame>.exr`, has
// one. Warns of each product without one.
std::vector<Product> ProductsWithFrames(const delegate::RenderPlan& plan,
                                        std::string_view scene) {
  std::vector<Product> products;
  if (plan.products.empty()) {
    // Its frame is $F4 with the fraction kept, as $FF matches it.
    products.push_back({
        .name = "the implicit product",
        .pattern = std::format("{}.$FF.exr",
                               std::filesystem::path(scene).stem().string()),
        .layer = "color",
    });
  }
  for (const delegate::PlannedProduct& product : plan.products) {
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
    });
  }
  return products;
}

// The most frames found twice an error lists; it counts the others.
constexpr std::size_t kTwiceListed = 10;

// A frame of a product that two run directories hold.
struct FrameTwice {
  // Its name below each run directory: "beauty.0024.exr".
  std::string name;
  // The run directory where it was found first.
  std::string first;
  // The other run directory that holds it.
  std::string second;
};

// The usage error of `product`'s frames found in two run directories,
// `twice`.
Error FoundTwice(std::string_view product, std::span<const FrameTwice> twice) {
  std::string list;
  for (const auto& [name, first, second] :
       twice.first(std::min(twice.size(), kTwiceListed))) {
    list += std::format("{}'{}' in '{}' and '{}'", list.empty() ? "" : "; ",
                        name, first, second);
  }
  if (twice.size() > kTwiceListed) {
    list += std::format("; and {} more", twice.size() - kTwiceListed);
  }
  return {ErrorCode::kInvalidArgument,
          std::format("encode: {} has frames in two run directories, so the "
                      "movie would take one of them at random: {}. Delete the "
                      "run directory whose frames do not belong in the movie",
                      product, list)};
}

// The frames of a product gathered from the run directories.
struct Gathered {
  // Each frame's name below its run's directory, and that directory.
  std::map<std::string, std::filesystem::path> frames;
  // The directories that hold any of its frames, in the runs' order.
  std::vector<std::filesystem::path> directories;
  // The frames two run directories hold.
  std::vector<FrameTwice> twice;

  // Adds the frame `name`, found in `directory`, or notes it in `twice`
  // when another directory holds it already.
  void Add(std::string name, const std::filesystem::path& directory) {
    const auto [kept, added] = frames.try_emplace(name, directory);
    if (!added) {
      twice.push_back({
          .name = std::move(name),
          .first = kept->second.string(),
          .second = directory.string(),
      });
    }
  }
};

// Adds the frames that `pieces`, the pieces of `pattern`'s file pattern,
// match in each of `runs` to `gathered`, an absolute pattern's one
// directory once. Fails with kUnavailable when a directory cannot be read.
std::expected<void, Error> Gather(std::string_view pattern,
                                  const std::vector<Piece>& pieces,
                                  std::span<const std::filesystem::path> runs,
                                  Gathered& gathered) {
  for (const std::filesystem::path& run : runs) {
    const Frames frames = FramesOf(pattern, run);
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

// The movie of `product`, its frames found in each of `runs`, beside them
// in `settings`. Fails with kInvalidArgument when it has none, or when two
// runs hold the same frame, and kUnavailable when a directory cannot be
// read.
std::expected<PlannedMovie, Error> PlanMovie(
    const Product& product, const std::filesystem::path& settings,
    std::span<const std::filesystem::path> runs) {
  const Frames movie = FramesOf(product.pattern, settings);
  Gathered gathered;
  if (auto added =
          Gather(product.pattern, PiecesOf(movie.pattern), runs, gathered);
      !added.has_value()) {
    return std::unexpected(added.error());
  }
  if (!gathered.twice.empty()) {
    return std::unexpected(FoundTwice(product.name, gathered.twice));
  }
  if (gathered.frames.empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("encode: {} has no frames in the run directories of '{}': "
                    "no file is named '{}' for any frame. Was it renamed since "
                    "the run, or never rendered?",
                    product.name, settings.string(), movie.pattern)));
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

// Checks that none of `movies` exists, since a movie is never replaced:
// fails with kInvalidArgument naming every one that does and saying to
// delete it, and with kUnavailable when one cannot be checked.
std::expected<void, Error> CheckNoMovieExists(
    const std::vector<PlannedMovie>& movies) {
  std::vector<std::string> existing;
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
      existing.push_back(std::format("'{}'", movie.file.string()));
    }
  }
  if (existing.empty()) {
    return {};
  }
  if (existing.size() == 1) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: the movie {} exists; delete it to encode "
                          "it again",
                          existing.front())));
  }
  return std::unexpected(Error(
      ErrorCode::kInvalidArgument,
      std::format(
          "encode: the movies {} exist; delete them to encode them "
          "again",
          std::ranges::to<std::string>(
              existing | std::views::join_with(std::string_view(", "))))));
}

}  // namespace

std::expected<std::vector<PlannedMovie>, Error> PlanMovies(
    const delegate::RenderPlan& plan, std::string_view scene,
    const std::filesystem::path& settings,
    std::span<const std::filesystem::path> runs) {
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
