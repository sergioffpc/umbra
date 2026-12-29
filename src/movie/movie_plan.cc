// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a movie is named, which layer it shows, and which movies are refused.
// What a planned movie is, is in include/umbra/movie/movie_plan.h.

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

#include "umbra/base/core/error.h"

namespace umbra::movie {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Whether `letter` separates a frame token from the rest of a file's name.
bool IsSeparator(char letter) {
  return letter == '.' || letter == '_' || letter == '-' || letter == ' ';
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

std::string MovieName(const MovieNaming& naming,
                      const std::optional<std::string>& product) {
  std::string name = naming.scene;
  if (product.has_value()) {
    name += "-" + *product;
  }
  if (!naming.timestamp.empty()) {
    name += "-" + naming.timestamp;
  }
  return name + ".mp4";
}

std::string DefaultLayer(std::span<const MovieLayer> layers) {
  for (const LayerKind kind : {LayerKind::kDenoisedColor, LayerKind::kColor}) {
    const auto found = std::ranges::find(layers, kind, &MovieLayer::kind);
    if (found != layers.end()) {
      return found->name;
    }
  }
  return {};
}

std::expected<void, Error> CheckMovieFile(
    const PlannedMovie& movie, std::span<const PlannedMovie> planned) {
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

std::string RemoveToEncodeAgain(std::span<const std::filesystem::path> movies) {
  std::string named;
  for (const std::filesystem::path& movie : movies) {
    named += std::format("{}'{}'", named.empty() ? "" : ", ", movie.string());
  }
  return std::format("remove {} to encode {} again", named,
                     movies.size() == 1 ? "it" : "them");
}

std::expected<void, Error> CheckNoMovieExists(
    std::span<const PlannedMovie> movies) {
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
  return std::unexpected(
      Error(ErrorCode::kInvalidArgument,
            std::format("encode: umbra never replaces a movie; {}",
                        RemoveToEncodeAgain(existing))));
}

}  // namespace umbra::movie
