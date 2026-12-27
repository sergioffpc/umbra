// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The plan of the movies that `umbra encode` makes: which movies, from which
// frames, into which files
// (docs/adr/0030-a-run-writes-into-its-own-directory.md).
// include/umbra/movie/encode.h owns what a movie is and how it is encoded.
//
// The problem. A render of an animation leaves thousands of image files. They
// belong to several render products, the images that the scene asks for, such
// as a color image and one of depths. On a render farm, each task has written
// its share of the frames into a run directory of its own
// (include/umbra/coordinator/directory/run_directory.h). Somebody has to sort
// out which files make one movie, and in which order.
//
// The solution. The scene says how it names the files of each product. So umbra
// reads the names from the scene, and looks in every run directory for files
// that have them:
//
//   output/shot010/final/          the settings' directory
//   ├── 1-24/                      a run directory
//   │   ├── beauty.0001.exr ─┐
//   │   └── ...              │
//   ├── 25-48/               ├──▶  one movie
//   │   ├── beauty.0025.exr ─┘
//   │   └── ...
//   └── shot010-beauty.mp4         the movie
//
// Finding the frames. The productName of a product holds a frame token, such as
// `$F4` in `beauty.$F4.exr`. A render puts the frame's number in its place
// (ExpandFrame in include/umbra/contract/product/outputs.h). Here the token
// stands for any number, so the name is a pattern, and every file that fits it
// is a frame. A product without a token has one image per run, which makes no
// movie.
//
// Since the names come from the scene, umbra notices a product without a single
// file. It was renamed since the render, or never rendered, and umbra says so.
//
// Settings without a product render the implicit product, named after the
// scene: `<scene>.<frame>.exr`. Its movie is `<scene>.mp4`.
//
// The name of the movie. It is the scene's name, a `-`, and the product's file
// name, without the extension and the token, and without a separator (`.`, `_`,
// `-` or a space) that is left at either end. So `beauty.$F4.exr` of
// `shot010.usda` gives `shot010-beauty.mp4`. The movie goes beside the run
// directories. When the productName has directories before the token, such as
// `color/beauty.$F4.exr`, the movie goes into the same directories there:
// `color/shot010-beauty.mp4`.
//
// A movie of unfinished frames has the local time at its end too, as
// `shot010-beauty-20261227154210.mp4`. So the movies of several reviews lie
// side by side, and the name without the time is that of the final movie.
//
// What umbra refuses. It never guesses which file is meant, and destroys
// nothing:
//
// - A frame that two run directories hold. Either could be the right one.
// - A movie that exists already. The user deletes it to encode again.
// - A run directory that lacks a frame that its name gives: `1-24/` with the
//   frames 1 to 20. Its run may have been killed or may still render, and the
//   movie would end too soon.
// - A frame that is missing between two run directories, such as `1-24/` and
//   `49-72/`. The encoder finds that out, once it reads the frames.
//
// What the movie shows. An image file has several layers, one for each render
// var, such as the color and the depth
// (include/umbra/contract/product/render_vars.h). A movie shows one. It is the
// first var whose source is the denoised color, the color cleaned of its grain,
// or else the first var whose source is the color. The source decides, and not
// the name that the scene gives the var.

#pragma once

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/coordinator/directory/run_directory.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<scene>-<product>.mp4`, with the timestamp before the
  // extension if there is one.
  std::filesystem::path file;
  // The paths of the product's frames, in the order of their names as text.
  // "beauty.10.exr" comes before "beauty.9.exr", so this is not the order of
  // their time codes. The encoder sorts them by the time code in each file.
  std::vector<std::string> frames;
  // The directories that hold the product's frames, one per run that holds
  // any. The errors about its frames name them.
  std::vector<std::filesystem::path> directories;
  // The layer the movie shows unless --layer names another. It is the first
  // denoised var, else the first color var, and empty when there is neither.
  std::string layer;
};

// Plans the movies of the runs of `scene`, whose render plan is `plan`.
// `settings` is the settings' directory, and `runs` are its runs of frames.
// `timestamp` ends the name of every movie, unless it is empty.
// Each product with a frame token gets its frames and its movie's file. A
// product without a frame token is left out with a warning, since one frame
// makes no movie. The file of every product lies in the run directory
// (coordinator::directory::CheckProductFiles). Fails with kInvalidArgument
// when:
// - no product has a frame token;
// - a product has no frames, naming it and the name searched for;
// - two run directories hold one frame of a product, naming the frames and
//   the directories;
// - a run directory lacks a frame of a product that its name gives, naming the
//   directory and the first such frame;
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
