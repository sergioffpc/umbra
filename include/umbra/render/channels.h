// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The names of the channels of a render var's layer, as a render writes
// them in a render product's OpenEXR file (product_file.h) and the umbra app
// sends them to tev (apps/umbra/tev.h), so that the file and the display
// agree.
//
// A render var is one quantity per pixel a render product holds, stored as
// a layer of the product's file named after the var: "color.R", "color.G".
// See include/umbra/render/render_vars.h.

#ifndef UMBRA_RENDER_CHANNELS_H_
#define UMBRA_RENDER_CHANNELS_H_

#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/core/safety.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// The names of the channels of a layer of `source` with `channels`
// channels: R, G, B, A for colors (color, denoised, albedo and light
// path expressions), Z for depth, X, Y, Z, W for vectors (normal and
// primvars), the first `channels` of them. The span views static storage,
// valid for the life of the process. A layer with more channels than names
// (more than 4, or more than 1 for depth) has its extra channels unnamed;
// the render delegate gives no var more than 4.
[[nodiscard]] std::span<const std::string_view> ChannelNames(
    RenderVarSource source, std::uint32_t channels);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_CHANNELS_H_
