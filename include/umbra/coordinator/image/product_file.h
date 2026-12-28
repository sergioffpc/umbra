// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The file of a render product: one OpenEXR image, with all that was rendered
// of one view (include/umbra/contract/product/render_vars.h). The coordinator
// node, the process that directs the render, writes it once the image is whole.
//
// The problem. The pixels alone are not enough for the programs that open the
// file later. A compositor, who joins images into one picture, has to know what
// red the numbers for red mean, and where the camera stood. A movie encoder has
// to know which moment each file shows, and how fast the moments pass. If the
// file does not say so, somebody has to, and may get it wrong.
//
// The solution. The file holds the pixels and says what they are. For example,
// a product with a color and a depth, at time code 12 of a stage that counts 24
// time codes per second:
//
//   beauty.0012.exr
//     ├── display window       the size of the whole image
//     ├── data window          the pixels that the file holds
//     ├── pixelAspectRatio     the width of a pixel over its height
//     ├── chromaticities       what red, green, blue and white are: ACEScg's
//     ├── worldToCamera        where the camera stands, as a matrix
//     ├── worldToNDC           where a point of the scene lands in the image
//     ├── software             "umbra <version>"
//     ├── frame                12
//     ├── framesPerSecond      24/1
//     ├── umbra:passes         64: the fewest passes that a pixel holds
//     └── channels             color.A, color.B, color.G, color.R, depth.Z
//
// These files explain the parts:
// - include/umbra/contract/product/image.h: the two windows;
// - include/umbra/base/colorimetry/colorimetry.h: ACEScg and chromaticities;
// - include/umbra/base/math/transform.h and
//   include/umbra/base/math/projection.h: the two matrices;
// - include/umbra/coordinator/image/channels.h: the names of the channels;
// - include/umbra/coordinator/image/frame_rate.h: the rate, as a fraction.
//
// Unfinished images. umbra may write the image of a product before all of its
// passes are rendered, to show it early
// (docs/adr/0090-a-frame-can-be-seen-before-it-is-finished.md). The file is the
// same as the final one, with more noise. umbra:passes tells the two apart: it
// is then below the samples per pixel of the product. The pixels of a zone hold
// the passes of that zone (include/umbra/contract/film/zone_passes.h), so they
// may differ; umbra:passes is the fewest, 0 when a pixel holds none. A resumed
// run reads it to know whether its checkpoint holds more than the image shows.
//
// Time codes and files. framesPerSecond counts the time codes of the stage, and
// not the files. A render with --step=2 gives a file every 2 time codes. At 24
// time codes per second, that is 12 files per second, and the attribute still
// says 24/1. A program that plays the files divides the rate by the distance
// between their frames, as umbra encode does (include/umbra/movie/encode.h).
//
// A write that fails. An older file may be there under the same name. The new
// one is written beside it, and takes its place only when it is complete and on
// the disk. So a crash of umbra or a loss of power leaves one of the two whole.
// Once WriteProduct returns, the new file outlasts a loss of power, on every
// file system that can flush a directory
// (include/umbra/base/bridge/oiio/oiio.h).

#pragma once

#include <expected>
#include <optional>
#include <string_view>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Writes `rendered`, a product of the frame at `time_code`, as an OpenEXR file
// at the product's path. It returns the size of the file on disk and the number
// of its channels.
//
// - Each var is a layer, whose channels are 16-bit or 32-bit floats, as the
//   var's type says.
// - The file sorts its channels by name, whatever the order of the vars.
// - `time_code` becomes the attribute frame. It is none for a scene without
//   animation, and the file then has neither frame nor framesPerSecond.
// - `time_codes_per_second`, the stage's rate, becomes framesPerSecond. It is
//   left out when FrameRateOf finds no fraction for it.
//
// Fails with kUnavailable when the file cannot be written. A file that was
// there before then stays as it was, unless only the flush of a directory
// failed. The new file is then in its place.
[[nodiscard]] std::expected<base::bridge::oiio::ExrWritten, base::core::Error>
WriteProduct(const contract::product::RenderedProduct& rendered,
             std::optional<base::quantity::TimeCode> time_code,
             base::quantity::TimeCodesPerSecond time_codes_per_second);

// How many passes the image in `file` holds, from its umbra:passes. It reads
// the header alone. None when there is no such file, when it cannot be read, or
// when its header does not say.
[[nodiscard]] std::optional<base::quantity::PassCount> PassesInFile(
    std::string_view file);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
