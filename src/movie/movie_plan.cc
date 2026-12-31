// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a movie is named, which layer it shows, and which movies are refused.
// What a planned movie is, is in include/umbra/movie/movie_plan.h.
//
// ChooseLayer reads the header of every frame of a product, and keeps the
// frames that lack the umbraDenoise layer. None lacking it, all lacking it and
// some lacking it are the three cases of the choice.

#include "umbra/movie/movie_plan.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"

namespace umbra::movie {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Whether `letter` separates a frame token from the rest of a file's name.
bool IsSeparator(char letter) {
  return letter == '.' || letter == '_' || letter == '-' || letter == ' ';
}

// `paths`, each quoted, and separated by commas: "'a', 'b'".
template <typename Path>
std::string QuotedList(std::span<const Path> paths) {
  std::string list;
  for (const Path& path : paths) {
    list += std::format("{}'{}'", list.empty() ? "" : ", ",
                        std::filesystem::path(path).string());
  }
  return list;
}

// The frames of `movie` whose files lack the layer `layer`, in the order of
// `movie.frames`. Fails when a header cannot be read, naming the product.
std::expected<std::vector<std::string>, Error> FramesWithout(
    const PlannedMovie& movie, std::string_view layer) {
  std::vector<std::string> lacking;
  for (const std::string& frame : movie.frames) {
    const auto header = base::bridge::oiio::ReadExrHeader(frame);
    if (!header.has_value()) {
      return std::unexpected(Error(header.error().code(),
                                   std::format("encode: {}: {}", movie.product,
                                               header.error().message())));
    }
    if (!std::ranges::contains(header->layers, layer,
                               &base::bridge::oiio::ExrHeaderLayer::name)) {
      lacking.push_back(frame);
    }
  }
  return lacking;
}

// The refusal of `movie`, of whose frames `lacking` lack the layer `denoised`
// and the others have it. It gives both ways out.
Error PartlyDenoised(const PlannedMovie& movie,
                     std::span<const std::string> lacking,
                     std::string_view denoised) {
  const std::string other =
      movie.layer.empty()
          ? std::string("choose a layer with --layer")
          : std::format("give --layer={} to show the color with its noise",
                        movie.layer);
  return {
      ErrorCode::kInvalidArgument,
      std::format("encode: {} has the layer '{}' in some frames only; "
                  "{} of its {} frames {} it: {}; run umbra denoise "
                  "to add it, or {}",
                  movie.product, denoised, lacking.size(), movie.frames.size(),
                  lacking.size() == 1 ? "lacks" : "lack", QuotedList(lacking),
                  other),
  };
}

}  // namespace

std::string ProductStem(std::string_view file_name, std::string_view product) {
  std::string stem(file_name);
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
  return stem;
}

std::string MovieName(std::string_view scene,
                      const std::optional<std::string>& product) {
  std::string name(scene);
  if (product.has_value()) {
    name += "-" + *product;
  }
  return name + ".mp4";
}

std::string DefaultLayer(std::span<const MovieLayer> layers) {
  const auto found =
      std::ranges::find(layers, LayerKind::kColor, &MovieLayer::kind);
  return found == layers.end() ? std::string() : found->name;
}

std::expected<ShownLayer, Error> ChooseLayer(const PlannedMovie& movie,
                                             std::string_view asked,
                                             std::string_view denoised) {
  if (!asked.empty()) {
    return ShownLayer{
        .name = std::string(asked),
        .choice = LayerChoice::kAsked,
    };
  }
  const auto lacking = FramesWithout(movie, denoised);
  if (!lacking.has_value()) {
    return std::unexpected(lacking.error());
  }
  if (lacking->empty()) {
    return ShownLayer{
        .name = std::string(denoised),
        .choice = LayerChoice::kDenoised,
    };
  }
  if (lacking->size() < movie.frames.size()) {
    return std::unexpected(PartlyDenoised(movie, *lacking, denoised));
  }
  if (movie.layer.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: {} has no color var, and its frames have no "
                          "layer '{}'; choose its layer with --layer",
                          movie.product, denoised)));
  }
  return ShownLayer{.name = movie.layer, .choice = LayerChoice::kNoisy};
}

std::expected<void, Error> CheckMovieFile(const MovieFile& movie,
                                          std::span<const MovieFile> named) {
  for (const MovieFile& other : named) {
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

std::string OverwriteToEncodeAgain(
    std::span<const std::filesystem::path> movies) {
  const std::string named = QuotedList(movies);
  const bool is_one = movies.size() == 1;
  return std::format("{} {} already; give --overwrite to replace {}", named,
                     is_one ? "exists" : "exist", is_one ? "it" : "them");
}

std::expected<void, Error> CheckNoMovieExists(
    std::span<const MovieFile> movies) {
  std::vector<std::filesystem::path> existing;
  for (const MovieFile& movie : movies) {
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
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            std::format("encode: {}", OverwriteToEncodeAgain(existing))));
}

}  // namespace umbra::movie
