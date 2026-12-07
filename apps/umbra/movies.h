// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The movies `umbra encode` makes of the runs of a scene and settings
// (docs/adr/0030-a-run-writes-into-its-own-directory.md): one per render
// product whose productName holds a frame token, of the frames it finds in
// every run directory of frames (include/umbra/resume/run_directory.h), so
// that the frames the tasks of a render farm rendered, each in a run
// directory of its own (`1-24/`, `25-48/`), make one movie. The movie is
// `<product>.mp4` in the settings' directory, beside the run directories,
// and is never replaced: one that exists is refused, until it is deleted.
// A frame found in two run directories is refused rather than taken from
// either; a frame missing between the first and the last is refused when
// the sequence is read (include/umbra/movie/encode.h, which also says how
// a movie is encoded).
//
// The stage names the products, so a product renamed since the run, or never
// rendered, is told apart from one whose frames are missing: its frames are
// the files whose names its productName gives for some frame, with $F, $F4
// and $FF matching any frame number (see ExpandFrame in
// include/umbra/render/outputs.h). The movie's name is the product's file name
// without its frame token, its extension and the separators the token
// leaves: `beauty.$F4.exr` makes `beauty.mp4`, in the directory where the
// product's name stops being fixed, resolved against the settings'
// directory. Settings without products render an
// implicit product, `<scene>.<frame>.exr`, whose movie is `<scene>.mp4`.
//
// A movie shows one layer of its frames: by default the product's first
// var whose source is the denoised color (sourceName denoised), else
// its first var of the color, whatever their prims are named. The implicit
// product's one var is color.

#ifndef UMBRA_APPS_UMBRA_MOVIES_H_
#define UMBRA_APPS_UMBRA_MOVIES_H_

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product, as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<product>.mp4`.
  std::filesystem::path file;
  // The product's frames found, in the order of their names.
  std::vector<std::string> frames;
  // The directories its frames were found in, one per run that holds any,
  // for the errors about its frames.
  std::vector<std::filesystem::path> directories;
  // The layer its movie shows unless --layer names another: its first
  // denoised var, else its first color var; empty when it has neither.
  std::string layer;
};

// The movies of the runs of `scene` whose plan is `plan`, in the settings'
// directory `settings`, of the frames of its run directories `runs`: for
// each product with a frame token, its frames and its movie's file; a
// product without one is left out with a warning, since one frame is no
// movie. Fails with kInvalidArgument when no product has a frame token,
// when a product has no frames, naming it and the name searched for, when
// two run directories hold the same frame of a product, naming the frames
// and the directories, when two products would make the same movie, and
// when any movie exists, naming each one that does and saying to remove
// it, since a movie is never replaced; with kUnavailable when a directory
// cannot be read or a movie's file cannot be checked.
[[nodiscard]] std::expected<std::vector<PlannedMovie>, core::Error> PlanMovies(
    const delegate::RenderPlan& plan, std::string_view scene,
    const std::filesystem::path& settings,
    std::span<const std::filesystem::path> runs);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_MOVIES_H_
