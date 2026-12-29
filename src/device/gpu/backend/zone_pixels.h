// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU finds the pixels of a zone. A zone is a run of image tiles with
// consecutive numbers in the image tile order
// (include/umbra/contract/product/image_tiles.h). This file owns the table of
// image tiles that a GPU reads, and how a wave's threads find their pixels in
// it.
//
// The problem. A GPU renders a step of a zone as waves of paths, and each
// thread of a wave takes one sample: one pixel, at one pass (paths.h). A
// thread knows only its own number. It has to turn that number into a pixel of
// the zone, with no list of the zone's pixels, which would take memory for
// every pixel of the image.
//
// The solution. The zone's pixels are counted from 0, image tile after image
// tile, and along the rows of each image tile. So the thread needs to know only
// where each image tile starts in that count. The table holds, for each image
// tile of the image, its pixels and the number of the image's pixels before it,
// in the image tile order:
//
//   image tiles, in their order:   0        1        2       3
//   pixels:                        16 × 16  16 × 16  8 × 16  16 × 4
//   first pixel:                   0        256      512     640
//
// A zone of image tiles 2 and 3 counts 128 + 64 pixels. Its position 130 is
// the pixel 512 + 130 = 642 of the image. That falls in image tile 3, which
// starts at 640, so it is the image tile's pixel 2: row 0, column 2. A thread
// finds the image tile by halving the zone's image tiles until one is left, a
// binary search: a zone of 256 image tiles takes 8 halvings.
//
// The table has one entry per image tile: 32,400 entries of 24 bytes for a
// window of 3840 × 2160 pixels. A GPU uploads it once per render product, and
// it does not change from one zone to the next.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// One image tile, as a GPU reads it from its table.
struct ImageTileSpan {
  // The image tile's pixels.
  contract::product::PixelWindow window;
  // Where its first pixel lies when the image's pixels are counted image tile
  // after image tile, in the image tile order: the pixels of the image tiles
  // numbered before it.
  base::quantity::PixelIndex first_pixel;
};
static_assert(sizeof(ImageTileSpan) == 24,
              "the host and the GPU's compiler lay an image tile out alike: "
              "four 32-bit numbers, then a 64-bit one");

// The table of `image_tiles`, the image tiles of a window numbered in its
// image tile order (contract::product::NumberImageTiles). Host code: it
// allocates.
[[nodiscard]] std::vector<ImageTileSpan> SpansOf(
    const std::vector<contract::product::PixelWindow>& image_tiles);

// The pixels of the image tiles of `zone`, which lie in `spans`.
UMBRA_HOST_DEVICE [[nodiscard]] inline std::uint64_t ZonePixelCount(
    std::span<const ImageTileSpan> spans,
    contract::product::Zone zone) UMBRA_NONBLOCKING {
  if (zone.end.Value() <= zone.first.Value()) {
    return 0;
  }
  const ImageTileSpan& last = spans.subspan(zone.end.Position() - 1, 1).front();
  const std::uint64_t end =
      static_cast<std::uint64_t>(last.first_pixel.Value()) +
      (static_cast<std::uint64_t>(last.window.width()) *
       static_cast<std::uint64_t>(last.window.height()));
  return end -
         spans.subspan(zone.first.Position(), 1).front().first_pixel.Value();
}

// The pixel at `position` of `zone`, whose image tiles lie in `spans`. The
// pixels of the zone are counted from 0, image tile after image tile, and
// along the rows of each, as the file description says. `position` is below
// ZonePixelCount.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::math::Point2i<base::math::Raster>
ZonePixelAt(std::span<const ImageTileSpan> spans, contract::product::Zone zone,
            std::uint64_t position) UMBRA_NONBLOCKING {
  const std::uint64_t pixel =
      spans.subspan(zone.first.Position(), 1).front().first_pixel.Value() +
      position;
  // The last image tile of [low, high) whose first pixel is at or before
  // `pixel`.
  std::uint32_t low = zone.first.Value();
  std::uint32_t high = zone.end.Value();
  while (high - low > 1) {
    const std::uint32_t middle = low + ((high - low) / 2);
    if (spans.subspan(middle, 1).front().first_pixel.Value() <= pixel) {
      low = middle;
    } else {
      high = middle;
    }
  }
  const ImageTileSpan& tile = spans.subspan(low, 1).front();
  const std::uint64_t within = pixel - tile.first_pixel.Value();
  const auto width = static_cast<std::uint64_t>(tile.window.width());
  return tile.window.first + base::math::Vector2i<base::math::Raster>(
                                 static_cast<std::int32_t>(within % width),
                                 static_cast<std::int32_t>(within / width));
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
