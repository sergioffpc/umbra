// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The layout of the render buffers a product renders into. The layout says
// which buffers a product has, in which order, with their channels and size.
// - The render delegate's render task creates these buffers for the
//   product, each frame.
// - The coordinator node of a distributed render folds the partial films of the
//   product into these buffers, and writes them.
//
// A product renders one render buffer per render var (see
// include/umbra/contract/product/render_vars.h). The denoised var needs three
// more inputs: the color, and two auxiliary features, the albedo and the normal
// (see include/umbra/coordinator/image/denoiser.h). A product with a denoised
// var renders all three. An input the product has no var of gets a buffer of
// its own. No file holds that buffer, but the denoise reads it.

#pragma once

#include <cstdint>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// One render buffer of a product. The buffer binds the AOV of `source`. It
// holds `channels` float32 channels per pixel. `fold` says how its plane of
// a film folds.
struct BufferSlot {
  // What the buffer holds. The source also names the AOV it binds.
  RenderVarSource source = RenderVarSource::kColor;
  // 1 to 4. A var's buffer takes the var's channels. A denoise input with
  // no var takes its source's channels from kRenderVars.
  base::quantity::ChannelCount channels{1};
  // How this var folds, pixel by pixel, from kRenderVars. The device films,
  // the partial films, the product film and the checkpoint all fold it this
  // way (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
  FoldKind fold = FoldKind::kMean;

  friend bool operator==(const BufferSlot&, const BufferSlot&) = default;
};

// The render buffers of a product. Each buffer is `size` pixels, the size
// of the product's data window. Two layouts are equal exactly when the same
// buffers can serve both.
struct BufferLayout {
  // The size of the product's data window: its columns, then its rows.
  base::math::Vector2i<base::math::Raster> size;
  // One slot per buffer, in the buffers' order (see LayoutOf).
  std::vector<BufferSlot> slots;

  friend bool operator==(const BufferLayout&, const BufferLayout&) = default;
};

// Returns the render buffers of `product`, in this order:
// 1. one buffer per var, in the product's order;
// 2. for a product with a denoised var, one buffer per denoise input that
//    the product has no var of. The inputs follow kRenderVars: color,
//    normal, albedo. Each takes its source's channels.
//
// Every buffer takes its source's fold kind.
[[nodiscard]] BufferLayout LayoutOf(const RenderProduct& product);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
