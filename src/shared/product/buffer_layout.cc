// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How LayoutOf builds a product's buffer layout. It adds one slot per var of
// the product, in the product's order. Each slot takes the var's channels and
// its source's fold kind. The slots then line up with the product's vars, from
// which the file's layers are written.

#include "umbra/shared/product/buffer_layout.h"

#include "umbra/shared/product/render_product.h"
#include "umbra/shared/product/render_vars.h"

namespace umbra::shared::product {

BufferLayout LayoutOf(const RenderProduct& product) {
  BufferLayout layout{
      .size = product.window.size(),
      .slots = {},
  };
  layout.slots.reserve(product.vars.size());
  for (const RenderVar& var : product.vars) {
    layout.slots.push_back({
        .source = var.source,
        .channels = var.channels,
        .fold = RenderVarOf(var.source).fold,
    });
  }
  return layout;
}

}  // namespace umbra::shared::product
