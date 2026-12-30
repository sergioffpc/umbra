// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The count of the pixels of an image's color that hold light. The coordinator
// node counts them when it writes a frame, and the frame's report keeps the
// count (include/umbra/coordinator/run/frame_report.h). `umbra stats` names a
// frame black when the count of a product is 0
// (docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md).
//
// The problem. A frame can come out black, as when a light is switched off by
// mistake, and still be written with success. Nothing in the figures of the
// render says so. Reading the image files back to find it takes minutes for a
// long sequence at 4K.
//
// The solution. The coordinator node holds every pixel of the color when it
// writes the file. It counts there the pixels whose red, green or blue is not
// 0, and that costs one read of memory that it reads anyway.
//
// Only the red, the green and the blue count. The alpha, a fourth channel, says
// how much of the pixel a surface covers, and a surface that no light reaches
// covers its pixel and is still black. A red, a green or a blue below 0 is a
// color outside ACEScg's triangle, and holds light. A pixel lit very faintly
// counts too: the rule has no threshold.

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// The pixels of `color` whose red, green or blue is not 0. `color` holds
// `channels` floats per pixel, 3 or 4, red, green and blue first, and is a
// whole number of pixels.
[[nodiscard]] base::quantity::PixelCount CountLitPixels(
    std::span<const float> color, base::quantity::ChannelCount channels);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
