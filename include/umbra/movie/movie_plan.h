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
// chooses the layer by what its frames hold. The frames come from the run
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
// A movie always has the same name, whether its frames are finished or not. So
// each try of one encode, as a render farm makes them, writes the same file
// (docs/adr/0099-a-movie-has-one-name-and-an-encode-runs-on-a-farm.md).
//
// What umbra refuses:
//
// - Two products that would make the same movie.
// - A movie that exists already, unless the user gives --overwrite. With it,
//   the new movie replaces the old one once it is complete
//   (include/umbra/movie/encode.h). Until then the old movie stays.
//
// What the movie shows. An image file has several layers, one for each render
// var, such as the color and the depth
// (include/umbra/contract/product/render_vars.h), and the layer of the
// denoised color that `umbra denoise` adds to the file, `umbraDenoise`
// (include/umbra/denoise/denoise_plan.h). A movie shows one layer, the same in
// every frame. ChooseLayer chooses it once for a product, from the headers of
// all its frames:
//
//   the product's frames          the movie shows
//   ─────────────────────────     ──────────────────────────────────────
//   all have umbraDenoise         umbraDenoise
//   none has it                   the first color layer, with its noise,
//                                 and `umbra encode` warns of it
//   some have it                  nothing: the product is refused, since
//                                 its movie would flicker between clean
//                                 and noisy frames
//
// --layer, when given, always decides, and no header is read for the choice.
// A layer named `denoised`, which a run of an earlier build writes for its
// denoised var, is not the umbraDenoise layer. What a layer holds decides the
// color layer, and not the name that the scene gives it.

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

// The file of a movie, and the product that makes it, as the refusals of a
// movie name them.
struct MovieFile {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<scene>-<product>.mp4`.
  std::filesystem::path file;
};

// A movie to encode: a product's frames and the file of its movie.
struct PlannedMovie {
  // The product as messages name it: its prim's path, or "the implicit
  // product".
  std::string product;
  // The movie's file, `<scene>-<product>.mp4`.
  std::filesystem::path file;
  // The paths of the product's frames, in the order of their names as text,
  // which is not that of their time codes. The encoder sorts them by the time
  // code in each file.
  std::vector<std::string> frames;
  // The directories that hold the product's frames. The errors about its
  // frames name them.
  std::vector<std::filesystem::path> directories;
  // The product's color layer: the first layer that holds the color, and
  // empty when there is none. The movie shows it when no frame has the
  // umbraDenoise layer and --layer names none.
  std::string layer;
  // How many of the frames are not finished: their run directory still holds
  // their checkpoint.
  base::quantity::FrameCount unfinished;
};

// A product's part of its movie's name. `file_name` is the name of the
// product's file, without its extension and its frame tokens: "beauty." for
// `beauty.$F4.exr`. The result is `file_name` without the separators at its two
// ends. Separators in the middle stay: "beauty..v2" stays as it is. When
// nothing is left, the last element of `product`, the product's path, stands
// for the name.
[[nodiscard]] std::string ProductStem(std::string_view file_name,
                                      std::string_view product);

// The name of a movie: the name of the scene `scene`, `product` after a `-`,
// and ".mp4". `product` is the product's ProductStem. Without it the movie is
// that of the implicit product, and has the scene's name alone.
[[nodiscard]] std::string MovieName(std::string_view scene,
                                    const std::optional<std::string>& product);

// What a layer of a product's images holds, as far as a movie tells layers
// apart.
enum class LayerKind : std::uint8_t {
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

// The color layer of `layers`: the first that holds the color. Empty when there
// is none.
[[nodiscard]] std::string DefaultLayer(std::span<const MovieLayer> layers);

// Why a movie shows the layer that ChooseLayer chose.
enum class LayerChoice : std::uint8_t {
  // --layer names it.
  kAsked,
  // Every frame of the product has the umbraDenoise layer.
  kDenoised,
  // No frame has the umbraDenoise layer, so the movie shows the color with its
  // noise.
  kNoisy,
};

// The layer that a movie shows, as ChooseLayer chooses it.
struct ShownLayer {
  // The layer's name in the frames' files.
  std::string name;
  // Why the movie shows it.
  LayerChoice choice = LayerChoice::kAsked;
};

// The layer that the movie of `movie` shows, chosen once for all its frames.
// `asked` is the layer of --layer, and empty without it. `denoised` is the
// name of the umbraDenoise layer. With `asked`, ChooseLayer returns it, reads
// no file, and leaves the check of the frames to ReadSequence. Without it,
// ChooseLayer reads the header of each frame, and chooses as the file's
// description says. Fails with kInvalidArgument when:
// - some frames have the layer `denoised` and others do not. The error lists
//   the frames without it, and says to run `umbra denoise` or to give
//   --layer with the color layer;
// - no frame has it, and the product has no color layer. The error says to
//   choose a layer with --layer.
// Fails as base::bridge::oiio::ReadExrHeader does when a header cannot be
// read.
[[nodiscard]] std::expected<ShownLayer, base::core::Error> ChooseLayer(
    const PlannedMovie& movie, std::string_view asked,
    std::string_view denoised);

// Checks that `movie` shares its file with none of `named`. Fails with
// kInvalidArgument, naming both products and the file, and saying to give
// their productNames different file names.
[[nodiscard]] std::expected<void, base::core::Error> CheckMovieFile(
    const MovieFile& movie, std::span<const MovieFile> named);

// The advice that ends the refusal of `umbra encode` when its movies already
// exist. A movie is replaced only on demand:
// - one movie: "'shot010-beauty.mp4' exists already; give --overwrite to
//   replace it";
// - several: "'a-beauty.mp4', 'a-albedo.mp4' exist already; give --overwrite
//   to replace them".
// `movies` holds at least one movie.
[[nodiscard]] std::string OverwriteToEncodeAgain(
    std::span<const std::filesystem::path> movies);

// Checks that the file of none of `movies` exists. `umbra encode` checks it
// unless --overwrite is given. Fails with kInvalidArgument, naming every movie
// that exists in OverwriteToEncodeAgain's words. Fails with kUnavailable when a
// movie's file cannot be checked.
[[nodiscard]] std::expected<void, base::core::Error> CheckNoMovieExists(
    std::span<const MovieFile> movies);

}  // namespace umbra::movie

UMBRA_ASSUME_NONNULL_END
