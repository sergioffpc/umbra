// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The layout of the render buffers a product renders into: which buffers
// the render delegate's render task creates for it, in each frame, and in
// which order, and which the coordinator of a distributed render folds its
// films into and writes.
//
// A product renders one render buffer per render var (see
// include/umbra/render/render_vars.h). Its denoised var is computed from the
// color and from two auxiliary features, the albedo and the normal (see
// include/umbra/render/denoiser.h), so a product with one renders those three
// too, into buffers of their own when it has no var of them: no file holds
// them, but the denoise reads them. The layout says which buffers that
// makes, with their channels and size.

#ifndef UMBRA_RENDER_BUFFER_LAYOUT_H_
#define UMBRA_RENDER_BUFFER_LAYOUT_H_

#include <cstdint>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// One render buffer of a product: the AOV of `source` it binds, with
// `channels` float32 channels per pixel, and how its plane of a film folds.
struct BufferSlot {
  // What the buffer holds, and so the name of the AOV it binds.
  RenderVarSource source = RenderVarSource::kColor;
  // 1 to 4, from the var, or from kRenderVars for a denoise input.
  std::uint32_t channels = 1;
  // From kRenderVars: how the devices' films, the partial films, the
  // coordinator's fold and the checkpoint fold this var, pixel by pixel
  // (docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md).
  device::FoldKind fold = device::FoldKind::kMean;

  friend bool operator==(const BufferSlot&, const BufferSlot&) = default;
};

// The render buffers of a product, each `width` by `height` pixels, its data
// window.
// Two layouts are equal exactly when the same buffers can serve both.
struct BufferLayout {
  // In pixels: the size of the product's data window.
  std::int32_t width = 0;
  std::int32_t height = 0;
  // In the order of the buffers: see LayoutOf.
  std::vector<BufferSlot> slots;

  friend bool operator==(const BufferLayout&, const BufferLayout&) = default;
};

// The render buffers of `product`: one per var, in its order, then, for a
// product with a denoised var, one per input of its denoise it has no
// var of, in the order of kRenderVars (color, normal, albedo), with the
// channels of its source; each with its source's fold kind.
[[nodiscard]] BufferLayout LayoutOf(const RenderProduct& product);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_BUFFER_LAYOUT_H_
