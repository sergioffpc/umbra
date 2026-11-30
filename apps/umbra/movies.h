// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The movies `umbra encode` makes of a run
// (docs/adr/0030-a-run-writes-into-its-own-directory.md): one per render
// product whose productName holds a frame token, of the frames it finds in
// the run directory (run_directory.h), written beside them as
// `<product>.mp4`. How a movie is encoded is include/umbra/movie/encode.h.
//
// The stage names the products, so a product renamed since the run, or never
// rendered, is told apart from one whose frames are missing: its frames are
// the files whose names its productName gives for some frame, with $F, $F4
// and $FF matching any frame number (see ExpandFrame in
// src/delegate/outputs.h). The movie's name is the product's file name
// without its frame token, its extension and the separators the token
// leaves: `beauty.$F4.exr` makes `beauty.mp4`, in the directory where the
// product's name stops being fixed. Settings without products render an
// implicit product, `<scene>.<frame>.exr`, whose movie is `<scene>.mp4`.
//
// A movie shows one layer of its frames: by default the product's first
// var whose source is the denoised color (sourceName denoisedColor), else
// its first var of the color, whatever their prims are named. The implicit
// product's one var is color.
//
// A run directory with a checkpoint holds a run that has not completed: it
// is suspended, failed or still rendering, and its frames are no movie yet.

#ifndef UMBRA_APPS_UMBRA_MOVIES_H_
#define UMBRA_APPS_UMBRA_MOVIES_H_

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "run_directory.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Checks that `directory`, the run directory under `root`, holds a run that
// completed: it exists, and holds no checkpoint. Fails with kInvalidArgument
// naming the directory and the root when it does not exist, and suggesting
// `umbra render --resume` when it holds a checkpoint; with kUnavailable
// when it cannot be read.
[[nodiscard]] std::expected<void, core::Error> CheckCompletedRun(
    const std::filesystem::path& directory, std::string_view root);

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product, as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<product>.mp4`.
  std::filesystem::path file;
  // The product's frames found, in the order of their names.
  std::vector<std::string> frames;
  // The layer its movie shows unless --layer names another: its first
  // denoisedColor var, else its first color var; empty when it has neither.
  std::string layer;
};

// The movies of the run of `scene` whose plan is `plan`, in its run
// directory `directory`: for each product with a frame token, its frames
// and its movie's file; a product without one is left out with a warning,
// since one frame is no movie. Fails with kInvalidArgument when no product
// has a frame token, when a product has no frames, naming it and the name
// searched for, when two products would make the same movie, and when a
// movie exists and `overwrite` does not say to replace it; with
// kUnavailable when a directory cannot be read.
[[nodiscard]] std::expected<std::vector<PlannedMovie>, core::Error> PlanMovies(
    const delegate::RenderPlan& plan, std::string_view scene,
    const std::filesystem::path& directory, Overwrite overwrite);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_MOVIES_H_
