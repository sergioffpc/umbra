// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the figures of a color are measured.
// include/umbra/coordinator/image/lit_pixels.h says why. Each pixel is read in
// turn: it counts as lit when one of its first three floats is not 0, and its
// luminance is added to a sum. The sum is a double, so that the luminance of
// millions of pixels adds up without losing the small ones. The mean divides
// the sum by the number of pixels at the end.

#include "umbra/coordinator/image/lit_pixels.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

namespace umbra::coordinator::image {
namespace {

// The floats of a pixel that hold its light: red, green and blue.
constexpr std::size_t kLightChannels = 3;

// The place of Y, the luminance, among the X, Y and Z of a color.
constexpr std::size_t kLuminance = 1;

}  // namespace

ColorFigures MeasureColor(std::span<const float> color,
                          base::quantity::ChannelCount channels) {
  const std::size_t stride = channels.Value();
  UMBRA_EXPECTS(stride >= kLightChannels, "a color has a red, green and blue");
  UMBRA_EXPECTS(color.size() % stride == 0, "a color is whole pixels");
  std::uint64_t lit = 0;
  double luminance = 0.0;
  for (std::size_t first = 0; first < color.size(); first += stride) {
    const std::span<const float, kLightChannels> rgb =
        color.subspan(first).first<kLightChannels>();
    if (std::ranges::any_of(rgb, [](float value) { return value != 0.0F; })) {
      ++lit;
    }
    base::colorimetry::Color pixel;
    std::ranges::copy(rgb, pixel.rgb.begin());
    luminance +=
        static_cast<double>(base::colorimetry::ToXyz(pixel).xyz.at(kLuminance));
  }
  const std::size_t pixels = color.size() / stride;
  return {
      .lit = base::quantity::PixelCount(lit),
      .mean_luminance =
          pixels == 0 ? 0.0 : luminance / static_cast<double>(pixels),
  };
}

}  // namespace umbra::coordinator::image
