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
// - include/umbra/movie/movie_plan.h names each movie, chooses the layer that
//   it shows, and refuses a movie that exists already.

#pragma once

#include <expected>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/movie/movie_plan.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A movie to encode. Its owner is include/umbra/movie/movie_plan.h.
using movie::PlannedMovie;

// Plans the movies of the runs of `scene`, whose render plan is `plan`.
// `settings` is the settings' directory, and `runs` are its runs of frames.
// `timestamp` ends the name of every movie, unless it is empty.
// Each product with a frame token gets its frames, its movie's file, and the
// count of its frames that are not finished, as
// coordinator::directory::FindProductFrames counts them. A
// product without a frame token is left out with a warning, since one frame
// makes no movie. The file of every product lies in the run directory
// (coordinator::directory::CheckProductFiles). Fails with kInvalidArgument
// when:
// - no product has a frame token;
// - the frames of a product are refused, as
//   coordinator::directory::FindProductFrames refuses them;
// - two products would make the same movie;
// - any movie exists, naming each and saying to remove it, since a movie is
//   never replaced.
// Fails with kUnavailable when a directory cannot be read, or a movie's file
// cannot be checked.
[[nodiscard]] std::expected<std::vector<PlannedMovie>, base::core::Error>
PlanMovies(const render::frontend::session::RenderPlan& plan,
           std::string_view scene, const std::filesystem::path& settings,
           std::span<const coordinator::directory::FoundRun> runs,
           std::string_view timestamp);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
