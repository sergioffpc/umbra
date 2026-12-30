// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pixels of a color that hold light are counted.
// include/umbra/coordinator/image/lit_pixels.h says why. Each pixel is read in
// turn, and counts when one of its first three floats is not 0.

#include "umbra/coordinator/image/lit_pixels.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"

namespace umbra::coordinator::image {
namespace {

// The floats of a pixel that hold its light: red, green and blue.
constexpr std::size_t kLightChannels = 3;

}  // namespace

base::quantity::PixelCount CountLitPixels(
    std::span<const float> color, base::quantity::ChannelCount channels) {
  const std::size_t stride = channels.Value();
  UMBRA_EXPECTS(stride >= kLightChannels, "a color has a red, green and blue");
  UMBRA_EXPECTS(color.size() % stride == 0, "a color is whole pixels");
  std::uint64_t lit = 0;
  for (std::size_t first = 0; first < color.size(); first += stride) {
    if (std::ranges::any_of(color.subspan(first, kLightChannels),
                            [](float value) { return value != 0.0F; })) {
      ++lit;
    }
  }
  return base::quantity::PixelCount(lit);
}

}  // namespace umbra::coordinator::image
