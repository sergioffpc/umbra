// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The movies that `umbra encode` plans from a scene's render plan. This file
// joins what three modules own:
//
// - the render plan says which products the scene has, and what each of their
//   layers holds (include/umbra/render/frontend/session/session.h);
// - include/umbra/coordinator/directory/product_frames.h finds the frames of
//   each product in the run directories;
// - include/umbra/movie/movie_plan.h names each movie, finds its color layer,
//   and refuses a movie that exists already. It also chooses, once the frames
//   are found, the layer that the movie shows.
//
// The movies are planned in two steps. NameMovies needs no frame, so
// `umbra encode --dry-run` runs it alone. FindMovieFrames then finds the frames
// of each movie.

#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/coordinator/directory/product_frames.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/movie/movie_plan.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A movie to encode. Its owner is include/umbra/movie/movie_plan.h.
using movie::PlannedMovie;

// What `umbra encode` does with a movie that exists already.
enum class ExistingMovies : std::uint8_t {
  // It refuses it, without --overwrite.
  kRefused,
  // It replaces it with the new movie, once that is complete, with
  // --overwrite.
  kReplaced,
};

// A movie named and checked, before its frames are found.
struct NamedMovie {
  // The product, as its frames are searched for. Its name is the product as
  // messages name it.
  coordinator::directory::FramedProduct product;
  // The movie's file; see PlannedMovie::file.
  std::filesystem::path file;
  // The product's color layer; see PlannedMovie::layer.
  std::string layer;
};

// Names the movies of `scene`, whose render plan is `plan`, in the settings'
// directory `settings`. It reads no run directory and no frame. Each product
// with a frame token gets its movie's file and its color layer. A product
// without a frame token is left out with a warning, since one frame makes no
// movie. The file of every product lies in the run directory
// (coordinator::directory::CheckProductFiles). Fails with kInvalidArgument
// when:
// - no product has a frame token;
// - two products would make the same movie;
// - a movie exists and `existing` is kRefused, naming each and saying to give
//   --overwrite.
// Fails with kUnavailable when a movie's file cannot be checked.
[[nodiscard]] std::expected<std::vector<NamedMovie>, base::core::Error>
NameMovies(const render::frontend::session::RenderPlan& plan,
           std::string_view scene, const std::filesystem::path& settings,
           ExistingMovies existing);

// The movies of `named`, each with its product's frames in `runs`, the runs of
// frames of the settings' directory `settings`, and the count of its frames
// that are not finished, as coordinator::directory::FindProductFrames counts
// them. Fails with kInvalidArgument
// when the frames of a product are refused, as
// coordinator::directory::FindProductFrames refuses them, and with
// kUnavailable when a directory cannot be read.
[[nodiscard]] std::expected<std::vector<PlannedMovie>, base::core::Error>
FindMovieFrames(std::span<const NamedMovie> named,
                const std::filesystem::path& settings,
                std::span<const coordinator::directory::FoundRun> runs);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
