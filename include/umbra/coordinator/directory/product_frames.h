// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frames of a product in the run directories of one settings' directory
// (include/umbra/coordinator/directory/run_directory.h): which files they are,
// and what is refused. `umbra encode` joins them into a movie
// (include/umbra/movie/movie_plan.h).
//
// The problem. A render of an animation leaves thousands of image files. They
// belong to several render products, the images that the scene asks for, such
// as a color image and one of depths. On a render farm, each task has written
// its share of the frames into a run directory of its own. Somebody has to sort
// out which files are the frames of one product, and in which order.
//
// The solution. The scene says how it names the files of each product. So umbra
// takes the name from the scene, and looks in every run directory for files
// that have it:
//
//   output/shot010/final/          the settings' directory
//   ├── 1-24/                      a run directory
//   │   ├── beauty.0001.exr ─┐
//   │   └── ...              │
//   └── 25-48/               ├──▶  the frames of one product
//       ├── beauty.0025.exr ─┘
//       └── ...
//
// Finding the frames. The productName of a product holds a frame token, such as
// `$F4` in `beauty.$F4.exr`. A render puts the frame's number in its place
// (ExpandFrame in include/umbra/contract/product/outputs.h). Here the token
// stands for any number, so the name is a pattern, and every file that fits it
// is a frame.
//
// Since the name comes from the scene, umbra notices a product without a single
// file. It was renamed since the render, or never rendered, and umbra says so.
//
// Settings without a product render the implicit product, named after the
// scene: `<scene>.<frame>.exr`.
//
// Where the frames are. A productName may have directories before its first
// token, such as `color/beauty.$F4.exr`. They are the same for every frame.
// Inside a run directory, they lead to the frames. Inside the settings'
// directory, they lead to where the product's movie goes:
//
//   color/beauty.$F4.exr   ──▶   color   and   beauty.$F4.exr
//                                directory     pattern
//
// What umbra refuses. It never guesses which file is meant:
//
// - A product without a frame in any run directory.
// - A frame that two run directories hold. Either could be the right one.
// - A run directory that lacks a frame that its name gives: `1-24/` with the
//   frames 1 to 20. Its run may have been killed or may still render.
//
// A frame that is missing between two run directories, such as `1-24/` and
// `49-72/`, is not found here. The encoder finds that out, once it reads the
// frames.
//
// The frames to denoise. `umbra denoise` takes each frame on its own
// (include/umbra/denoise/denoise.h), so it needs fewer of these rules:
//
// - Every product is searched for, with or without a frame token. A product
//   without one has one image in each run directory, under the same name.
// - The run of the default time counts too: its one frame is a still.
// - A frame that a run directory's name gives and that is not there is
//   counted, and not refused. So is a product without any frame.
// - A frame that two run directories hold is refused, as for a movie.

#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/directory/run_directory.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::directory {

// A product whose frames are searched for. For a movie, it is one with a frame
// token.
struct FramedProduct {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string name;
  // The product's productName, with its tokens unexpanded, and without a
  // directory that it enters and leaves again. The render names its files in
  // the same way (InDirectory in include/umbra/contract/product/outputs.h).
  std::string pattern;
  // The scene's file, when umbra names the product's files after it: the
  // implicit product. None for a product of the settings.
  std::optional<std::string> scene;
};

// `product` as its frames are searched for. Its pattern is its productName
// without a directory that it enters and leaves again. None when the
// productName has no frame token: its run has one image of it.
[[nodiscard]] std::optional<FramedProduct> FramedProductOf(
    const contract::product::PlannedProduct& product);

// `product` as its frames to denoise are searched for, with a frame token or
// without one. Its pattern is its productName without a directory that it
// enters and leaves again.
[[nodiscard]] FramedProduct SearchedProductOf(
    const contract::product::PlannedProduct& product);

// The implicit product of settings without a product, for a run of the scene's
// file `scene`. Its pattern is `<scene-stem>.$FF.exr`: a render writes the
// frame's number with its fraction
// (ImplicitProductFile in include/umbra/contract/product/outputs.h), which
// $FF matches.
[[nodiscard]] FramedProduct ImplicitFramedProduct(std::string_view scene);

// Where a product's frames are: the directory that is the same for all of them,
// and the pattern of their paths below it.
struct FrameFiles {
  // The directory, resolved against the run directory.
  std::filesystem::path directory;
  // The pattern, with '/' between its directories when it has any.
  std::string pattern;
};

// Where the frames of the productName `name` are in the run directory
// `run`. `name` holds a frame token. With the settings' directory as `run`, the
// result's directory is where the product's movie goes.
[[nodiscard]] FrameFiles FrameFilesOf(std::string_view name,
                                      const std::filesystem::path& run);

// `name` without its frame tokens: "beauty.$F4" gives "beauty.". The tokens
// are $F, $F4 and $FF, as ExpandFrame reads them.
[[nodiscard]] std::string WithoutFrameTokens(std::string_view name);

// The frames of a product, found in the run directories.
struct ProductFrames {
  // The paths of the frames, in the order of their names as text.
  // "beauty.10.exr" comes before "beauty.9.exr", so this is not the order of
  // their time codes.
  std::vector<std::string> frames;
  // The directories that hold the frames, one per run that holds any, in the
  // runs' order.
  std::vector<std::filesystem::path> directories;
  // How many of the frames are not finished: their run directory holds the
  // checkpoint of their frame. A checkpoint of a frame that the run's name
  // does not give is no frame of the product.
  base::quantity::FrameCount unfinished;
};

// Finds the frames of `product` in `runs`, the runs of frames of the settings'
// directory `settings`. Fails with kInvalidArgument when:
// - the product has no frame in any run, naming it and the name searched for;
// - two run directories hold one frame, naming the frames and the directories;
// - a run directory lacks a frame that its name gives, naming the directory
//   and the first such frame. The advice depends on whether the run holds a
//   checkpoint.
// Fails with kUnavailable when a directory cannot be read. `runs` holds at
// least one run.
[[nodiscard]] std::expected<ProductFrames, base::core::Error> FindProductFrames(
    const FramedProduct& product, const std::filesystem::path& settings,
    std::span<const FoundRun> runs);

// A frame to denoise, found in a run directory.
struct FrameToDenoise {
  // Its path.
  std::filesystem::path file;
  // The directory of the run that holds it, where its checkpoint is when the
  // frame is not finished.
  std::filesystem::path run;
};

// The frames of a product to denoise, found in the run directories.
struct FramesToDenoise {
  // The frames that are there, in the order of their paths as text below the
  // directory that holds them.
  std::vector<FrameToDenoise> frames;
  // The frames that the names of the run directories give and that are not
  // there, by their time codes. None is the frame of the default time.
  std::vector<std::optional<base::quantity::TimeCode>> missing;
};

// Finds the frames of `product` to denoise in `runs`, the runs of the
// settings' directory `settings`, the run of the default time among them.
// `runs` may be empty. Fails with kInvalidArgument when two run directories
// hold one frame, naming the frames and the directories, or when the name of a
// run directory gives more frames than one run renders. Fails with
// kUnavailable when a directory cannot be read.
[[nodiscard]] std::expected<FramesToDenoise, base::core::Error>
FindFramesToDenoise(const FramedProduct& product,
                    const std::filesystem::path& settings,
                    std::span<const FoundRun> runs);

}  // namespace umbra::coordinator::directory

UMBRA_ASSUME_NONNULL_END
