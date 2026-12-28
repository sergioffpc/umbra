// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The table of image tiles that a GPU uploads for each render product.
// src/device/gpu/backend/zone_pixels.h explains it. Each entry's first pixel is
// the sum of the pixels of the entries before it.

#include "zone_pixels.h"

#include <cstdint>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

std::vector<ImageTileSpan> SpansOf(
    const std::vector<contract::product::PixelWindow>& image_tiles) {
  std::vector<ImageTileSpan> spans;
  spans.reserve(image_tiles.size());
  base::quantity::PixelIndex first;
  for (const contract::product::PixelWindow& window : image_tiles) {
    spans.push_back({.window = window, .first_pixel = first});
    first += base::quantity::PixelCount(
        static_cast<std::uint32_t>(window.width() * window.height()));
  }
  return spans;
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
