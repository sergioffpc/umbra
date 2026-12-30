// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The plan of a movie that `umbra encode` makes: its file, its frames and the
// layer that it shows (docs/adr/0030-a-run-writes-into-its-own-directory.md).
// include/umbra/movie/encode.h owns what a movie is and how it is encoded.
//
// The problem. A scene's settings ask for several render products, and each
// becomes a movie of its own. Each movie needs a file that tells it from the
// others, and that a user recognizes. And an image of a product holds several
// layers, of which a movie shows one.
//
// The solution. The movie is named after the scene and the product, and umbra
// chooses the layer by what it holds. The frames come from the run
// directories (include/umbra/coordinator/directory/product_frames.h).
//
// The movie's name. It is the scene's name, a `-`, and the product's file
// name, without the extension and the frame token, and without a separator
// (`.`, `_`, `-` or a space) that is left at either end. So `beauty.$F4.exr` of
// `shot010.usda` gives `shot010-beauty.mp4`:
//
//   output/shot010/final/          the settings' directory
//   ├── 1-24/                      a run directory, with frames
//   ├── 25-48/
//   └── shot010-beauty.mp4         the movie
//
// The movie goes beside the run directories. When the productName has
// directories before the token, such as `color/beauty.$F4.exr`, the movie goes
// into the same directories there: `color/shot010-beauty.mp4`.
//
// The movie of the implicit product, the one image of settings without a
// product, is `<scene>.mp4`.
//
// A movie of unfinished frames has the local time at its end too, as
// `shot010-beauty-20261227154210.mp4`. So the movies of several reviews lie
// side by side, and the name without the time is that of the final movie.
//
// What umbra refuses. It destroys nothing:
//
// - Two products that would make the same movie.
// - A movie that exists already. The user deletes it to encode again.
//
// What the movie shows. An image file has several layers, one for each render
// var, such as the color and the depth
// (include/umbra/contract/product/render_vars.h). A movie shows one. It is the
// first layer that holds the denoised color, the color cleaned of its grain,
// or else the first that holds the color. What the layer holds decides, and
// not the name that the scene gives it.

#pragma once

#include <cstdint>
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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::movie {

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<scene>-<product>.mp4`, with the timestamp before the
  // extension if there is one.
  std::filesystem::path file;
  // The paths of the product's frames, in the order of their names as text,
  // which is not that of their time codes. The encoder sorts them by the time
  // code in each file.
  std::vector<std::string> frames;
  // The directories that hold the product's frames. The errors about its
  // frames name them.
  std::vector<std::filesystem::path> directories;
  // The layer the movie shows unless --layer names another. It is the first
  // denoised layer, else the first color layer, and empty when there is
  // neither.
  std::string layer;
  // How many of the frames are not finished: their run directory still holds
  // their checkpoint.
  base::quantity::FrameCount unfinished;
};

// What the names of the movies of one command share.
struct MovieNaming {
  // The scene's name, at their start.
  std::string scene;
  // The date and time at their end. Empty when every frame is finished.
  std::string timestamp;
};

// A product's part of its movie's name. `file_name` is the name of the
// product's file, without its extension and its frame tokens: "beauty." for
// `beauty.$F4.exr`. The result is `file_name` without the separators at its two
// ends. Separators in the middle stay: "beauty..v2" stays as it is. When
// nothing is left, the last element of `product`, the product's path, stands
// for the name.
[[nodiscard]] std::string ProductStem(std::string_view file_name,
                                      std::string_view product);

// The name of a movie: the scene's name, `product` after a `-`, the timestamp
// after another when there is one, and ".mp4". `product` is the product's
// ProductStem. Without it the movie is that of the implicit product, and has
// the scene's name alone.
[[nodiscard]] std::string MovieName(const MovieNaming& naming,
                                    const std::optional<std::string>& product);

// What a layer of a product's images holds, as far as a movie tells layers
// apart.
enum class LayerKind : std::uint8_t {
  // The color, cleaned of its grain.
  kDenoisedColor,
  // The color.
  kColor,
  // Anything else, such as a depth. A movie shows it only when asked to.
  kOther,
};

// A layer of a product's images.
struct MovieLayer {
  // The layer's name in the image file.
  std::string name;
  // What the layer holds.
  LayerKind kind = LayerKind::kOther;
};

// The layer of `layers` that a movie shows by default: the first denoised
// color, else the first color. Empty when there is neither.
[[nodiscard]] std::string DefaultLayer(std::span<const MovieLayer> layers);

// Checks that `movie` shares its file with none of `planned`. Fails with
// kInvalidArgument, naming both products and the file, and saying to give
// their productNames different file names.
[[nodiscard]] std::expected<void, base::core::Error> CheckMovieFile(
    const PlannedMovie& movie, std::span<const PlannedMovie> planned);

// The advice that ends the refusal of `umbra encode` when its movies already
// exist. umbra never replaces a movie, as it never replaces a run directory, so
// the words follow coordinator::directory::RemoveToRenderAgain:
// - one movie: "remove 'shot010-beauty.mp4' to encode it again";
// - several: "remove 'a-beauty.mp4', 'a-albedo.mp4' to encode them again".
// `movies` holds at least one movie.
[[nodiscard]] std::string RemoveToEncodeAgain(
    std::span<const std::filesystem::path> movies);

// Checks that the file of none of `movies` exists, since a movie is never
// replaced. Fails with kInvalidArgument, naming every movie that exists and
// saying to remove it, in RemoveToEncodeAgain's words. Fails with kUnavailable
// when a movie's file cannot be checked.
[[nodiscard]] std::expected<void, base::core::Error> CheckNoMovieExists(
    std::span<const PlannedMovie> movies);

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
