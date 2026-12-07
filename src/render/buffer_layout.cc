// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product's buffer layout is built.
//
// 1. One slot per var of the product, in its order, with the var's
//    channels and its source's fold kind, so that the first slots line up
//    with the product's vars, from which the file's layers are written.
// 2. If the product has a denoised var, one slot per source the
//    denoise reads (DenoiseRole::kInput in kRenderVars) of which it has no
//    var, in the table's order, with the source's channels and fold kind.

#include "umbra/render/buffer_layout.h"

#include <algorithm>

#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

namespace umbra::render {
namespace {

// Whether `product` has a var of `source`.
bool HasVar(const RenderProduct& product, RenderVarSource source) {
  return std::ranges::contains(product.vars, source, &RenderVar::source);
}

// Whether the denoise of `product` reads the source of `var`, a row of
// kRenderVars, and the product has no var of it, so that it needs a
// buffer no file holds.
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

}  // namespace umbra::render
