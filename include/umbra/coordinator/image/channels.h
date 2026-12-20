// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The names of the channels of a render var's layer. Two places use them,
// so that the file and the display agree:
// - a render writes them in a render product's OpenEXR file
//   (include/umbra/coordinator/image/product_file.h);
// - the umbra app sends them to tev (apps/umbra/tev.h).
//
// A render var is one quantity per pixel that a render product holds. The
// product's file stores it as a layer named after the var: "color.R",
// "color.G". See include/umbra/contract/product/render_vars.h.

#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Returns the names of the channels of a layer of `source` with `channels`
// channels. The names are the first `channels` of a set:
// - R, G, B, A for colors: color, denoised, albedo and lpe;
// - Z for depth;
// - X, Y, Z, W for vectors: normal and primvar.
//
// The span views static storage, valid for the life of the process. A
// layer with more channels than its set has names gets no name for the
// extra ones. That is more than 4, or more than 1 for depth. The render
// delegate gives no var more than 4.
[[nodiscard]] std::span<const std::string_view> ChannelNames(
    contract::product::RenderVarSource source,
    base::quantity::ChannelCount channels);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
