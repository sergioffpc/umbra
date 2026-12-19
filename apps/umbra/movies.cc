// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How PlanMovies finds the movies of the runs, and their frames. See
// movies.h.
//
// 1. For each product, PlanMovies splits its productName where the name
//    stops being fixed:
//    a. The directories before the first frame token are where the frames
//       are, resolved against each run directory. Resolved against the
//       settings' directory, they are where the movie is.
//    b. The rest is a pattern of literal text and frame tokens.
// 2. PlanMovies lists each run's directory, and keeps the files that the
//    pattern matches. It lists recursively only when the pattern has
//    directories of its own.
//    a. A frame token matches an optional minus sign and digits. The token
//       $FF also matches a fraction after them.
//    b. A file's path below its run's directory is its frame's name. The
//       pattern gives that name to one frame alone. So two runs that hold
//       one name hold the same frame.
//    c. An absolute productName gives every run the same directory, which
//       PlanMovies lists once.
// 3. PlanMovies names the movie after the pattern's file name, without its
//    extension, its tokens and the separators around them. It checks that
//    no two products share a movie. Once every movie is planned, it checks
//    that none exists, and names each one that does. A movie is never
//    replaced.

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

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra {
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

// The frame token at the start of `text`, and its length. The tokens are
// $FF, $F4 or $F, tried longest first as ExpandFrame matches them. Returns
// kText and 0 when there is no token.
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
// fixed, and the pattern of the frames' paths below it.
struct Frames {
  // The directory, resolved against the run directory.
  std::filesystem::path directory;
  // The pattern, with '/' between its directories when it has any.
  std::string pattern;
};

// Where the frames of the productName `name` are in the run directory
// `run`. `name` holds a frame token. Given a settings' directory as `run`,
// it is where the movie is.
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

// The files below `frames.directory` that `frames.pattern` matches.
// `pieces` are the pattern's pieces. Returns none when the directory does
// not exist. Fails with kUnavailable when the directory cannot be read.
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

// The name of the movie of the frames that `pattern` matches, for the
// product `product`. It is the pattern's file name without its extension,
// its frame tokens and the separators at its ends, then ".mp4". When nothing
// is left, the last element of the product's path stands for the name.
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
    });
  }
  return products;
}

// The most frames found twice that an error lists. The error counts the
// others.
constexpr std::size_t kTwiceListed = 10;

// A frame of a product that two run directories hold.
struct FrameTwice {
  // The frame's name below each run directory: "beauty.0024.exr".
  std::string name;
  // The run directory where the frame was found first.
  std::string first;
  // The other run directory that holds the frame.
  std::string second;
};

// The usage error for the frames `twice` of `product`, found in two run
// directories.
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
  // Each frame's name below its run's directory, mapped to that directory.
  std::map<std::string, std::filesystem::path> frames;
  // The directories that hold any of its frames, in the runs' order.
  std::vector<std::filesystem::path> directories;
  // The frames two run directories hold.
  std::vector<FrameTwice> twice;

  // Adds the frame `name`, found in `directory`. Notes the frame in `twice`
  // instead when another directory holds it already.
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

// Adds to `gathered` the frames that `pieces` match in each of `runs`.
// `pieces` are the pieces of the file pattern of `pattern`. An absolute
// pattern's one directory is read once. Fails with kUnavailable when a
// directory cannot be read.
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

// Plans the movie of `product` in `settings`, beside the run directories
// `runs` that hold its frames. Fails with kInvalidArgument when the product
// has no frames, or when two runs hold the same frame. Fails with
// kUnavailable when a directory cannot be read.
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
