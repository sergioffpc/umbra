// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenEXR file of a render product: one layer per render var, with the
// product's windows, camera matrices, frame and frame rate.
//
// A render product is an image file a render writes, holding render vars:
// see include/umbra/render/render_vars.h. Its display window is its resolution
// and its data window the pixels it renders: see include/umbra/device/image.h.
// The camera matrices are for row vectors, in meters: see
// include/umbra/device/render_data.h.

#ifndef UMBRA_RENDER_PRODUCT_FILE_H_
#define UMBRA_RENDER_PRODUCT_FILE_H_

#include <expected>
#include <optional>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// Writes `rendered`, a product of `frame`, as its OpenEXR file at the
// product's path: each var a layer of half or float channels, as its type
// asks, named as channels.h names them, the layers sorted by name, not in the
// product's order (see include/umbra/ext/oiio/oiio.h); worldToCamera,
// worldToNDC, the file's pixel aspect ratio and the software ("umbra
// <version>") as attributes. Unless `frame` is none (the default time), the
// file also holds the frame, its time code, as `frame`, and the stage's rate,
// `time_codes_per_second`, as OpenEXR's standard `framesPerSecond`, a rational
// (24/1, or 24000/1001 for 23.976), or left out when the rate has no fraction:
// see FrameRateOf in frame_rate.h. The rate counts the stage's time codes, not
// the files: a sequence rendered with --step=2 holds frames 2 time codes apart,
// so it has half as many files per second. Gives the file's bytes on disk and
// its channels. Fails with kUnavailable when the file cannot be written, the
// file left as it was.
[[nodiscard]] std::expected<ext::oiio::ExrWritten, core::Error> WriteProduct(
    const RenderedProduct& rendered, std::optional<double> frame,
    double time_codes_per_second);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_PRODUCT_FILE_H_
