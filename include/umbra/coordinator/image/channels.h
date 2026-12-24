// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The names of the channels of a render var. A render var is one quantity that
// an image holds for every pixel, such as the color. A channel is one of the
// numbers that the quantity takes, such as the red
// (include/umbra/contract/product/render_vars.h).
//
// The problem. In an OpenEXR file, a channel is found by its name, and a
// program tells from the name what the channel is. The red of the var "color"
// is the channel "color.R", and a depth ends in ".Z". Two parts of umbra name
// channels, and both must choose the same names:
//
// - the coordinator node, as it writes a render product's file
//   (include/umbra/coordinator/image/product_file.h);
// - the display, as it sends the same var to the viewer tev (apps/umbra/tev.h).
//
// The solution. Both ask ChannelNames. It gives the part after the dot, and the
// caller puts the var's name in front.

#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Returns the names of the channels of a var of `source` with `channels`
// channels. They are the first `channels` names of a set:
// - R, G, B, A for colors: color, denoised, albedo and lpe;
// - Z for the depth;
// - X, Y, Z, W for the rest: normal and primvar.
//
// The names stay valid for the life of the process. A var with more channels
// than its set has names gets no name for the extra ones. No var of a product
// has that many: a depth has 1 channel, and any other var at most 4
// (kMaxChannels in include/umbra/contract/product/render_vars.h).
[[nodiscard]] std::span<const std::string_view> ChannelNames(
    contract::product::RenderVarSource source,
    base::quantity::ChannelCount channels);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
