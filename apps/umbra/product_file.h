// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenEXR file of a render product: one layer per render var, with the
// product's windows, camera matrices and frame.
//
// A render product is an image file a render writes, holding render vars:
// see src/delegate/render_vars.h. Its display window is its resolution and
// its data window the pixels it renders: see include/umbra/device/image.h.
// The camera matrices are for row vectors, in meters: see
// include/umbra/device/render_data.h.

#ifndef UMBRA_APPS_UMBRA_PRODUCT_FILE_H_
#define UMBRA_APPS_UMBRA_PRODUCT_FILE_H_

#include <expected>
#include <optional>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/oiio/oiio.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra {

// Writes `rendered`, a product of `frame`, as its OpenEXR file at the
// product's path: each var a layer of half or float channels, as its type
// asks, named as channels.h names them; worldToCamera, worldToNDC, the file's
// pixel aspect ratio, the software ("umbra <version>") and, unless `frame` is
// none (the default time), the frame as attributes. Gives the file's bytes
// on disk and its channels. Fails with kUnavailable when the file cannot be
// written, the file left as it was.
[[nodiscard]] std::expected<ext::oiio::ExrWritten, core::Error> WriteProduct(
    const delegate::RenderedProduct& rendered, std::optional<double> frame);

}  // namespace umbra

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_PRODUCT_FILE_H_
