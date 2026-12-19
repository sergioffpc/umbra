// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The movies that `umbra encode` makes of the runs of one scene and one
// render settings (docs/adr/0030-a-run-writes-into-its-own-directory.md).
// It makes one movie for each render product whose productName holds a
// frame token. The movie takes the frames it finds in every run directory
// of the frames (include/umbra/coordinator/directory/run_directory.h). So the
// frames that the tasks of a render farm render make one movie, though each
// task has its own run directory (`1-24/`, `25-48/`).
//
// The movie is `<product>.mp4` in the settings' directory, beside the run
// directories. A movie is never replaced: `umbra encode` refuses a movie
// that exists, until someone deletes it. It refuses a frame found in two run
// directories, rather than take it from either. It refuses a frame missing
// between the first and the last as it reads the frames
// (include/umbra/movie/encode.h, which also says how a movie is encoded).
//
// The stage names the products. So `umbra encode` tells a product renamed
// since the run, or never rendered, apart from one whose frames are missing. A
// product's frames are the files whose names its productName gives for
// some frame. The tokens $F, $F4 and $FF match any frame number (see
// ExpandFrame in include/umbra/contract/product/outputs.h). The movie's name is
// the product's file name without its frame token, its extension and the
// separators the token leaves. So `beauty.$F4.exr` makes `beauty.mp4`. The
// movie goes in the directory where the product's name stops being fixed,
// resolved against the settings' directory. Settings without products
// render an implicit product, `<scene>.<frame>.exr`, whose movie is
// `<scene>.mp4`.
//
// A movie shows one layer of its frames. By default it is the product's
// first var whose source is the denoised color (sourceName denoised). Else
// it is the product's first var of the color. The names of the var prims do
// not matter. The implicit product's one var is color.

#pragma once

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<product>.mp4`.
  std::filesystem::path file;
  // The paths of the product's frames, in the order of their names.
  std::vector<std::string> frames;
  // The directories that hold the product's frames, one per run that holds
  // any. The errors about its frames name them.
  std::vector<std::filesystem::path> directories;
  // The layer the movie shows unless --layer names another. It is the first
  // denoised var, else the first color var, and empty when there is neither.
  std::string layer;
};

// Plans the movies of the runs of `scene`, whose render plan is `plan`.
// `settings` is the settings' directory, and `runs` are its run directories.
// Each product with a frame token gets its frames and its movie's file. A
// product without a frame token is left out with a warning, since one frame
// makes no movie. Fails with kInvalidArgument when:
// - no product has a frame token;
// - a product has no frames, naming it and the name searched for;
// - two run directories hold one frame of a product, naming the frames and
//   the directories;
// - two products would make the same movie;
// - any movie exists, naming each and saying to remove it, since a movie is
//   never replaced.
// Fails with kUnavailable when a directory cannot be read, or a movie's file
// cannot be checked.
[[nodiscard]] std::expected<std::vector<PlannedMovie>, base::core::Error>
PlanMovies(const render::frontend::session::RenderPlan& plan,
           std::string_view scene, const std::filesystem::path& settings,
           std::span<const std::filesystem::path> runs);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END
