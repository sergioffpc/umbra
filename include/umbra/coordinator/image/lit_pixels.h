// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator node measures of an image's color when it writes a
// frame: the count of the pixels that hold light, and the mean luminance. The
// frame's report keeps both (include/umbra/coordinator/run/frame_report.h), and
// `umbra stats` reads them to name the frames to look at
// (docs/adr/0102-umbra-stats-names-the-frames-to-look-at-from-figures-their-writer-measures.md,
// docs/adr/0106-umbra-stats-names-the-frames-that-stand-out-by-rules-with-a-threshold.md).
//
// The problem. A frame can come out wrong and still be written with success:
// black, as when a light is switched off by mistake, or much brighter or
// darker than the frames around it. Nothing in the figures of the render says
// so. Reading the image files back to find it takes minutes for a long
// sequence at 4K.
//
// The solution. The coordinator node holds every pixel of the color when it
// writes the file. It measures the two figures there, in one read of memory
// that it reads anyway.
//
// Lit pixels. A pixel holds light when its red, green or blue is not 0. Only
// those three count. The alpha, a fourth channel, says how much of the pixel a
// surface covers, and a surface that no light reaches covers its pixel and is
// still black. A red, a green or a blue below 0 is a color outside ACEScg's
// triangle, and holds light. A pixel lit very faintly counts too: the rule has
// no threshold.
//
// Mean luminance. The luminance of a pixel is how bright it looks, whatever its
// color. It is the Y of the pixel's color in CIE XYZ
// (include/umbra/base/colorimetry/colorimetry.h): a sum of the red, the green
// and the blue, each with its own weight. The eye is most sensitive to green,
// so green weighs the most, about 0.67, and blue the least, about 0.05.
// ACEScg's white, a red, green and blue of 1, has a luminance of 1. The mean
// luminance adds up the luminance of every pixel, and divides by the number of
// pixels. It is a ratio to that white, with no unit: a gray wall may hold
// 0.18, and a lamp seen by the camera 100.
//
//   pixel     red    green   blue    luminance
//   white     1      1       1       1
//   green     0      1       0       0.674
//   black     0      0       0       0
//   mean                             (1 + 0.674 + 0) / 3 = 0.558

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// The figures of a color, as the file's description says.
struct ColorFigures {
  // The pixels whose red, green or blue is not 0.
  base::quantity::PixelCount lit;
  // The mean, over every pixel, of its luminance. 0 for a color of no pixel.
  double mean_luminance = 0.0;
};

// The figures of `color`. `color` holds `channels` floats per pixel, 3 or 4,
// red, green and blue first, and is a whole number of pixels.
[[nodiscard]] ColorFigures MeasureColor(std::span<const float> color,
                                        base::quantity::ChannelCount channels);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
