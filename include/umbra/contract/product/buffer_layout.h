// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Which blocks of memory a render product needs, in which order, and of what
// size. The list is the product's buffer layout.
//
// The problem. A render product is one image file, and holds render vars: a
// color, a depth and others (include/umbra/contract/product/render_vars.h).
// Each var needs a render buffer, a block of memory with its channels for every
// pixel. Two processes need the list. A render node renders the vars, and sends
// them as numbers in a row. The coordinator node, which directs the render,
// merges those numbers into its own. If the two had the vars in another order,
// depths would be merged into colors.
//
// The solution. LayoutOf makes the list from the product alone, by one rule. So
// both sides get the same list:
//
// - The render task of a render node makes the product's render buffers from
//   it, for each frame (src/render/frontend/session/render_task.h).
// - The coordinator node plans the product's film from it, one plane per var
//   that devices render. It then takes the images to write in the same order.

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

// One render buffer of a product, with float32 channels.
struct BufferSlot {
  // What the buffer holds. Hydra knows the buffer by the name of this source in
  // kRenderVars (include/umbra/contract/product/render_vars.h).
  RenderVarSource source = RenderVarSource::kColor;
  // The channels per pixel, 1 to 4: those of the buffer's var.
  base::quantity::ChannelCount channels{1};
  // How two films of this var merge, pixel by pixel, from kRenderVars. The
  // device films, the partial films, the product film and the checkpoint all
  // fold it this way
  // (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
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

// Returns the render buffers of `product`: one per var, in the product's order,
// with the var's channels. Every buffer takes its source's fold kind.
[[nodiscard]] BufferLayout LayoutOf(const RenderProduct& product);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
