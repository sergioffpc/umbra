// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of a frame, as the coordinator node writes them: which
// image files there are, how large, and what each pixel holds.
//
// The problem. The coordinator node writes the images, and folds what the
// render nodes send for them
// (include/umbra/coordinator/run/coordinator_node.h). So it has to know the
// products exactly as the render nodes do. A render node reads them through
// Hydra, OpenUSD's interface to renderers. The coordinator node has no Hydra.
//
// The solution. The coordinator node reads the RenderSettings prim, which
// describes the products, without Hydra
// (include/umbra/base/bridge/usd/render_settings.h). It gives what it read to
// the same rules that the render nodes use
// (include/umbra/contract/product/settings_products.h). So both sides end up
// with the same products. Then the coordinator node works out where each file
// goes.
//
// Three values are missing here, because only a camera model gives them, and
// the coordinator node has none: the matrices worldToCamera and worldToNDC of a
// product, and the pixel aspect ratio of its file. The render nodes send them
// when they commit each frame (kCommitted,
// include/umbra/network/protocol/protocol.h). Until then, the two matrices are
// the identity, and the pixel aspect ratio is the product's own.
//
// What umbra denoise needs. A run never denoises. `umbra denoise` takes the
// noise out of the frames on disk later, from three layers of each frame: the
// color, the albedo and the normal (include/umbra/denoise/denoiser.h). A
// product that has the color and lacks either of the two others renders well,
// and cannot be denoised. The run says so as it starts, so that the scene can
// be fixed before its frames render (DenoiseWarnings).

#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/settings_products.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// Where the products of a frame are written, and of which frame they are.
struct ProductPlace {
  // The scene's file, which names the implicit product's file.
  std::string_view scene;
  // The run directory, which each productName starts from. Empty means the
  // current directory.
  std::string_view directory;
  // The frame's time code, which expands the frame tokens in the file names.
  // None means the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The rectangle of the image that the run renders, if it has one
  // (include/umbra/contract/product/crop.h).
  std::optional<contract::product::Crop> crop = std::nullopt;
};

// The products of `settings`, at the frame and in the directory that `place`
// gives, with the windows that its crop leaves them. Each file name is taken
// from that directory. Each file is prepared for writing, so that a file that
// cannot be written is found before anything renders. A product that the crop
// leaves without a pixel is named in outside_crop, and its file is not
// prepared.
//
// Fails as contract::product::ProductsOf does. Fails with kInvalidArgument when
// a file leads out of the directory (contract::product::CheckInRunDirectory) or
// is not .exr, and with kUnavailable when a file cannot be written.
[[nodiscard]] std::expected<contract::product::SettingsProducts,
                            base::core::Error>
ProductsOf(const base::bridge::usd::SettingsPrim& settings,
           const ProductPlace& place);

// Checks that `crop` leaves a pixel to some product of `settings`, read at
// `time_code`, as a run with that crop needs. `scene` is the scene's file,
// which names the implicit product. It prepares no file, so that `umbra render
// --dry-run` can check a crop. Fails as contract::product::ProductsOf does.
[[nodiscard]] std::expected<void, base::core::Error> CheckCrop(
    const base::bridge::usd::SettingsPrim& settings, std::string_view scene,
    std::optional<base::quantity::TimeCode> time_code,
    const contract::product::Crop& crop);

// One warning per product of `frames` that `umbra denoise` cannot denoise: a
// product that has a color var and lacks an albedo var, a normal var or both.
// `frames` holds the products of each frame of a run, and a product that
// several frames hold warns once, as its first frame has it. `settings` is the
// path of the RenderSettings prim, which the implicit product takes as its
// path. Each warning names the product and what it lacks:
//
//   render product /Render/beauty lacks the albedo and the normal, so umbra
//   denoise cannot denoise it
//
// A product without a color var gives none, since it has nothing to denoise.
[[nodiscard]] std::vector<std::string> DenoiseWarnings(
    std::span<const std::vector<contract::product::RenderProduct>> frames,
    std::string_view settings);

// Whether the frame of `settings` is guided, as their umbra:pathGuiding says.
// Fails as contract::product::PathGuidingOf does.
[[nodiscard]] std::expected<contract::product::PathGuiding, base::core::Error>
PathGuidingOf(const base::bridge::usd::SettingsPrim& settings);

// The image tile order that `settings` choose with umbra:imageTileOrder
// (include/umbra/contract/product/image_tiles.h). The coordinator node reads it
// once for the run, and sends it to every render node with the run. Fails as
// contract::product::ImageTileOrderOf does.
[[nodiscard]] std::expected<contract::product::ImageTileOrder,
                            base::core::Error>
ImageTileOrderOf(const base::bridge::usd::SettingsPrim& settings);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
