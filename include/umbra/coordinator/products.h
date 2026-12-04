// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of a frame as the coordinator of a distributed render
// writes them, from the RenderSettings prim read without Hydra
// (include/umbra/ext/usd/render_settings.h): the coordinator holds no
// scene and no render index, yet folds each product's films and writes its
// file, so it reads what the render delegate commits of each product by
// the same rules (include/umbra/render/render_vars.h,
// include/umbra/render/outputs.h): its file, its data window, its samples
// per pixel and its vars.
//
// What only the camera gives is not read here: the coordinator has no
// camera model. A product's worldToCamera, worldToNDC and file pixel
// aspect ratio come from the render nodes, whose sync evaluated the
// cameras, with their commit of each frame (kCommitted,
// include/umbra/remote/protocol.h); until then they are the identity and
// the product's own.

#ifndef UMBRA_COORDINATOR_PRODUCTS_H_
#define UMBRA_COORDINATOR_PRODUCTS_H_

#include <expected>
#include <optional>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// Where a frame's products are written, and of which frame.
struct ProductPlace {
  // The scene's file, which names the implicit product's file.
  std::string_view scene;
  // The directory relative productNames resolve against; empty for the
  // current directory.
  std::string_view directory;
  // The frame, which expands the files' frame tokens; none for the default
  // time.
  std::optional<double> frame;
};

// The products of `settings` at a frame placed by `place`, or their implicit
// one, of one half color var, when it names none, as the render delegate
// commits them: each file expanded, resolved and prepared for writing, the
// vars umbra does not render left out, umbra:samplesPerPixel from the
// product, else the settings, else 64. Fails with kInvalidArgument when a
// product has no orderedVars, no camera, no var umbra renders, a data
// window that holds no pixel, a file that is not .exr, or a samples per
// pixel that is not an int above 0; kUnavailable when a file cannot be
// written.
[[nodiscard]] std::expected<std::vector<render::RenderProduct>, core::Error>
ProductsOf(const ext::usd::SettingsPrim& settings, const ProductPlace& place);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_PRODUCTS_H_
