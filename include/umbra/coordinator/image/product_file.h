// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenEXR file of a render product. It holds one layer per render var,
// with the product's windows, camera matrices, frame and frame rate.
//
// A render product is an image file that a render writes, holding render
// vars; see include/umbra/contract/product/render_vars.h. Its display window is
// its resolution. Its data window is the pixels it renders; see
// include/umbra/contract/product/image.h. The camera matrices are for row
// vectors, in meters; see include/umbra/contract/prim/render_data.h.

#pragma once

#include <expected>
#include <optional>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Writes `rendered`, a product of the frame at `time_code`, as its OpenEXR
// file at the product's path. The file holds:
//
// - each var as a layer of half or float channels, as the var's type asks,
//   named as channels.h names them;
// - as attributes, worldToCamera, worldToNDC, the file's pixel aspect ratio,
//   the chromaticities of ACEScg, which its colors are in, and the software
//   ("umbra <version>").
//
// The layers are sorted by name, not in the product's order (see
// include/umbra/base/bridge/oiio/oiio.h). Unless `time_code` is none (the
// default time), the file also holds the time code, as `frame`. It then holds
// the stage's rate, `time_codes_per_second`, as OpenEXR's standard
// `framesPerSecond`. The rate is a rational: 24/1, or 24000/1001 for 23.976.
// It is left out when there is none; see FrameRateOf in frame_rate.h.
//
// The rate counts the stage's time codes, not the files. A sequence rendered
// with --step=2 holds frames 2 time codes apart. So it has half as many
// files per second. Gives the file's bytes on disk and its channels. Fails
// with kUnavailable when the file cannot be written, and leaves the file as
// it was.
[[nodiscard]] std::expected<base::bridge::oiio::ExrWritten, base::core::Error>
WriteProduct(const contract::product::RenderedProduct& rendered,
             std::optional<base::quantity::TimeCode> time_code,
             base::quantity::TimeCodesPerSecond time_codes_per_second);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
