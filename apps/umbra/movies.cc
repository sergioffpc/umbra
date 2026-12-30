// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the movies of a scene's runs are planned. See apps/umbra/movies.h.
//
// NameMovies:
// 1. Read the products with a frame token from the render plan, and what each
//    of their layers holds.
// 2. Name the movie after the scene and the product's file. Two products with
//    the same movie are refused.
// 3. Once every movie is named, check that none exists, unless --overwrite is
//    given. The error names all that do.
//
// FindMovieFrames then finds the frames of each product in the run
// directories.

#include "movies.h"

#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/product_frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/movie/movie_plan.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::coordinator::directory::FoundRun;
using ::umbra::coordinator::directory::FramedProduct;

// A product with a frame token, as NameMovies sees it.
struct Product {
  // The product, as its frames are searched for.
  FramedProduct framed;
  // The layer its movie shows by default; see PlannedMovie::layer.
  std::string layer;
};

// What the layer of `var` holds, as a movie tells layers apart.
movie::LayerKind LayerKindOf(const contract::product::PlannedVar& var) {
  if (var.source == contract::product::RenderVarSource::kDenoisedColor) {
    return movie::LayerKind::kDenoisedColor;
  }
  return var.source == contract::product::RenderVarSource::kColor
             ? movie::LayerKind::kColor
             : movie::LayerKind::kOther;
}

// The layer that the movie of a product with `vars` shows by default.
std::string DefaultLayerOf(
    std::span<const contract::product::PlannedVar> vars) {
  std::vector<movie::MovieLayer> layers;
  layers.reserve(vars.size());
  for (const contract::product::PlannedVar& var : vars) {
    layers.push_back({.name = var.name, .kind = LayerKindOf(var)});
  }
  return movie::DefaultLayer(layers);
}

// The products of `plan` that have a frame token, for a run of `scene`. The
// implicit product of settings without products has one. Warns of each product
// without one.
std::vector<Product> ProductsWithFrames(
    const render::frontend::session::RenderPlan& plan, std::string_view scene) {
  std::vector<Product> products;
  if (plan.products.empty()) {
    products.push_back({
        .framed = coordinator::directory::ImplicitFramedProduct(scene),
        .layer = "color",
    });
  }
  for (const contract::product::PlannedProduct& product : plan.products) {
    auto framed = coordinator::directory::FramedProductOf(product);
    if (!framed.has_value()) {
      UMBRA_LOG_WARNING(kCore,
                        "encode: the productName of {}, '{}', has no frame "
                        "token, so its run has one image of it: one image "
                        "makes no movie, and it is left out",
                        product.path, product.name);
      continue;
    }
    products.push_back({
        .framed = *std::move(framed),
        .layer = DefaultLayerOf(product.vars),
    });
  }
  return products;
}

// The product's part of the name of the movie of `product`, whose frames
// `pattern` matches below their directory. None for the implicit product,
// whose movie has the scene's name alone.
std::optional<std::string> StemOf(const FramedProduct& product,
                                  std::string_view pattern) {
  if (product.scene.has_value()) {
    return std::nullopt;
  }
  const std::string file_name =
      std::filesystem::path(pattern).filename().replace_extension().string();
  return movie::ProductStem(
      coordinator::directory::WithoutFrameTokens(file_name), product.name);
}

// Names the movie of `product` of the scene named `scene`, in `settings`. With
// the settings' directory in a run's place, the directory of the product's
// frames is where its movie goes.
NamedMovie NameMovie(const Product& product, std::string_view scene,
                     const std::filesystem::path& settings) {
  const coordinator::directory::FrameFiles beside =
      coordinator::directory::FrameFilesOf(product.framed.pattern, settings);
  return NamedMovie{
      .product = product.framed,
      .movie =
          {
              .product = product.framed.name,
              .file = beside.directory /
                      movie::MovieName(scene,
                                       StemOf(product.framed, beside.pattern)),
              .frames = {},
              .directories = {},
              .layer = product.layer,
              .unfinished = {},
          },
  };
}

}  // namespace

std::expected<std::vector<NamedMovie>, Error> NameMovies(
    const render::frontend::session::RenderPlan& plan, std::string_view scene,
    const std::filesystem::path& settings, ExistingMovies existing) {
  const std::vector<Product> products = ProductsWithFrames(plan, scene);
  if (products.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("encode: no product of the settings '{}' has a frame "
                          "token, so there is no movie to make",
                          plan.settings)));
  }
  const std::string name = std::filesystem::path(scene).stem().string();
  std::vector<NamedMovie> named;
  std::vector<PlannedMovie> movies;
  for (const Product& product : products) {
    NamedMovie movie = NameMovie(product, name, settings);
    if (auto checked = movie::CheckMovieFile(movie.movie, movies);
        !checked.has_value()) {
      return std::unexpected(checked.error());
    }
    movies.push_back(movie.movie);
    named.push_back(std::move(movie));
  }
  if (existing == ExistingMovies::kRefused) {
    if (auto checked = movie::CheckNoMovieExists(movies);
        !checked.has_value()) {
      return std::unexpected(checked.error());
    }
  }
  return named;
}

std::expected<std::vector<PlannedMovie>, Error> FindMovieFrames(
    std::span<const NamedMovie> named, const std::filesystem::path& settings,
    std::span<const FoundRun> runs) {
  std::vector<PlannedMovie> movies;
  movies.reserve(named.size());
  for (const NamedMovie& movie : named) {
    auto frames = coordinator::directory::FindProductFrames(movie.product,
                                                            settings, runs);
    if (!frames.has_value()) {
      return std::unexpected(frames.error());
    }
    PlannedMovie planned = movie.movie;
    planned.frames = std::move(frames->frames);
    planned.directories = std::move(frames->directories);
    planned.unfinished = frames->unfinished;
    movies.push_back(std::move(planned));
  }
  return movies;
}

}  // namespace umbra
