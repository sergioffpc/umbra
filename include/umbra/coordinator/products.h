// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of a frame, as the coordinator node writes them. The
// coordinator node reads the RenderSettings prim without Hydra
// (include/umbra/ext/usd/render_settings.h). It holds no scene and no render
// index, yet it folds each product film and writes the product's file.
//
// The coordinator node converts each product by the render module's rules. The
// render delegate commits a product by the same rules
// (include/umbra/render/settings_products.h). A product has a file, a
// framing, a data window, samples per pixel and render vars.
//
// This file reads nothing that only the camera gives, since the coordinator
// node has no camera model. The render nodes evaluate the cameras in their
// sync. They send a product's worldToCamera, worldToNDC and file pixel aspect
// ratio when they commit each frame (kCommitted,
// include/umbra/remote/protocol.h). Before that, the two transforms are the
// identity, and the pixel aspect ratio is the product's own.

#pragma once

#include <expected>
#include <optional>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// Where the products of a frame are written, and which frame they hold.
struct ProductPlace {
  // The scene's file, which names the implicit product's file.
  std::string_view scene;
  // The directory that a relative productName resolves against. Empty means
  // the current directory.
  std::string_view directory;
  // The frame's time code, which expands the frame tokens in the file names.
  // None means the default time.
  std::optional<double> time_code;
};

// The products of `settings` at the frame and place `place` gives.
// render::ProductsOf converts them. Then each relative file resolves against
// the directory, and is prepared for writing.
//
// ProductsOf fails as render::ProductsOf does. It also fails with
// kInvalidArgument when a file is not .exr, and with kUnavailable when a
// file cannot be written.
[[nodiscard]] std::expected<std::vector<render::RenderProduct>, core::Error>
ProductsOf(const ext::usd::SettingsPrim& settings, const ProductPlace& place);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
