// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The layout of the render buffers a product renders into: what the render
// task keeps them across frames by, as long as it does not change.
//
// A product renders one render buffer per render var (see
// src/delegate/render_vars.h). Its denoisedColor var is computed from the
// color and from two auxiliary features, the albedo and the normal (see
// src/delegate/denoiser.h), so a product with one renders those three too,
// into buffers of their own when it has no var of them: no file holds
// them, but the denoise reads them. The layout says which buffers that
// makes, with their channels and size; while it stays the same from one
// frame to the next, the buffers are reused rather than reallocated.

#ifndef UMBRA_DELEGATE_BUFFER_LAYOUT_H_
#define UMBRA_DELEGATE_BUFFER_LAYOUT_H_

#include <cstdint>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// One render buffer of a product: the AOV of `source` it binds, with
// `channels` float32 channels per pixel.
struct BufferSlot {
  // What the buffer holds, and so the name of the AOV it binds.
  RenderVarSource source = RenderVarSource::kColor;
  // 1 to 4, from the var, or from kRenderVars for a denoise input.
  std::uint32_t channels = 1;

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
// product with a denoisedColor var, one per input of its denoise it has no
// var of, in the order of kRenderVars (color, normal, albedo), with the
// channels of its source.
[[nodiscard]] BufferLayout LayoutOf(const RenderProduct& product);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_BUFFER_LAYOUT_H_
