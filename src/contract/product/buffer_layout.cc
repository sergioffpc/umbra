// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How LayoutOf builds a product's buffer layout.
//
// 1. LayoutOf adds one slot per var of the product, in the product's order.
//    Each slot takes the var's channels and its source's fold kind. The
//    first slots then line up with the product's vars. The file's layers
//    are written from those vars.
// 2. If the product has a denoised var, LayoutOf adds one slot per denoise
//    input that the product has no var of. A denoise input is a source of
//    DenoiseRole::kInput in kRenderVars. The slots follow the table's
//    order, with each source's channels and fold kind.

#include "umbra/contract/product/buffer_layout.h"

#include <algorithm>

#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"

namespace umbra::contract::product {
namespace {

// Whether `product` has a var of `source`.
bool HasVar(const RenderProduct& product, RenderVarSource source) {
  return std::ranges::contains(product.vars, source, &RenderVar::source);
}

// Whether `var`, a row of kRenderVars, is a denoise input that `product`
// has no var of. Such an input needs a buffer that no file holds.
bool IsMissingInput(const RenderProduct& product, const RenderVarTraits& var) {
  return var.denoise == DenoiseRole::kInput && !HasVar(product, var.source);
}

}  // namespace

BufferLayout LayoutOf(const RenderProduct& product) {
  BufferLayout layout{
      .width = product.window.width(),
      .height = product.window.height(),
      .slots = {},
  };
  layout.slots.reserve(product.vars.size() + kRenderVars.size());
  for (const RenderVar& var : product.vars) {
    layout.slots.push_back({
        .source = var.source,
        .channels = var.channels,
        .fold = RenderVarOf(var.source).fold,
    });
  }
  if (!HasVar(product, RenderVarSource::kDenoisedColor)) {
    return layout;
  }
  for (const RenderVarTraits& var : kRenderVars) {
    if (IsMissingInput(product, var)) {
      layout.slots.push_back({
          .source = var.source,
          .channels = var.channels,
          .fold = var.fold,
      });
    }
  }
  return layout;
}

}  // namespace umbra::contract::product
