// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a GPU finds the pixels of a zone (src/device/gpu/backend/
// zone_pixels.h). A wave counts the pixels of its zone from 0, image tile after
// image tile in the image tile order, and each thread turns its count into a
// pixel of the image. Every pixel of the zone has to come once, and no pixel
// outside it.

#include "zone_pixels.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::device::gpu::backend {
namespace {

using base::quantity::ImageTileIndex;
using contract::product::PixelWindow;
using contract::product::Zone;

// A window of `width` × `height` pixels from (0, 0).
PixelWindow WindowOf(std::int32_t width, std::int32_t height) {
  return {.first = {0, 0}, .end = {width, height}};
}

// The image tiles of `window`, numbered row after row.
std::vector<ImageTileSpan> SpansOfRows(const PixelWindow& window) {
  return SpansOf(contract::product::NumberImageTiles(
      window, contract::product::kImageTileSize,
      contract::product::ImageTileOrder::kScanline));
}

// The pixels of `zone`, as each of its positions gives them, in order.
std::vector<std::pair<std::int32_t, std::int32_t>> PixelsOfZone(
    const std::vector<ImageTileSpan>& spans, Zone zone) {
  std::vector<std::pair<std::int32_t, std::int32_t>> pixels;
  const std::uint64_t count = ZonePixelCount(spans, zone);
  for (std::uint64_t position = 0; position < count; ++position) {
    const base::math::Point2i<base::math::Raster> pixel =
        ZonePixelAt(spans, zone, position);
    pixels.emplace_back(pixel.x(), pixel.y());
  }
  return pixels;
}

// Each image tile starts where the pixels of those before it end. A window of
// 40 × 20 pixels has image tiles of 16 × 16, 16 × 16 and 8 × 16 in its first
// row, then 16 × 4, 16 × 4 and 8 × 4.
TEST(ZonePixelsTest, StartsEachImageTileAfterThePixelsBefore) {
  const std::vector<ImageTileSpan> spans = SpansOfRows(WindowOf(40, 20));
  ASSERT_EQ(spans.size(), 6U);
  std::vector<std::uint64_t> firsts;
  for (const ImageTileSpan& span : spans) {
    firsts.push_back(span.first_pixel.Value());
  }
  EXPECT_EQ(firsts, (std::vector<std::uint64_t>{0, 256, 512, 640, 704, 768}));
}

// A zone counts the pixels of its image tiles: here the 8 × 16 at the end of
// the first row, and the 16 × 4 that starts the second.
TEST(ZonePixelsTest, CountsThePixelsOfItsImageTiles) {
  const std::vector<ImageTileSpan> spans = SpansOfRows(WindowOf(40, 20));
  EXPECT_EQ(ZonePixelCount(
                spans, {.first = ImageTileIndex(2), .end = ImageTileIndex(4)}),
            128U + 64U);
  EXPECT_EQ(ZonePixelCount(
                spans, {.first = ImageTileIndex(3), .end = ImageTileIndex(3)}),
            0U);
}

// A position runs along the rows of its image tile, then on to the next image
// tile of the zone.
TEST(ZonePixelsTest, RunsAlongTheRowsOfEachImageTile) {
  const std::vector<ImageTileSpan> spans = SpansOfRows(WindowOf(40, 20));
  const Zone zone{.first = ImageTileIndex(2), .end = ImageTileIndex(4)};
  EXPECT_EQ(ZonePixelAt(spans, zone, 0),
            (base::math::Point2i<base::math::Raster>(32, 0)));
  EXPECT_EQ(ZonePixelAt(spans, zone, 9),
            (base::math::Point2i<base::math::Raster>(33, 1)));
  EXPECT_EQ(ZonePixelAt(spans, zone, 127),
            (base::math::Point2i<base::math::Raster>(39, 15)));
  EXPECT_EQ(ZonePixelAt(spans, zone, 128),
            (base::math::Point2i<base::math::Raster>(0, 16)));
  EXPECT_EQ(ZonePixelAt(spans, zone, 191),
            (base::math::Point2i<base::math::Raster>(15, 19)));
}

// In Hilbert order, the zones of a window that starts away from (0, 0) give
// each of its pixels once, and only its pixels.
TEST(ZonePixelsTest, GivesEveryPixelOfTheZonesOnce) {
  const PixelWindow window{.first = {3, 5}, .end = {103, 75}};
  const std::vector<ImageTileSpan> spans =
      SpansOf(contract::product::NumberImageTiles(
          window, contract::product::kImageTileSize,
          contract::product::ImageTileOrder::kHilbert));
  std::set<std::pair<std::int32_t, std::int32_t>> seen;
  std::size_t given = 0;
  for (const Zone zone :
       contract::product::ZonesOf(contract::product::WholeImageOf(window),
                                  base::quantity::ImageTileCount(7))) {
    for (const auto& pixel : PixelsOfZone(spans, zone)) {
      EXPECT_GE(pixel.first, 3);
      EXPECT_LT(pixel.first, 103);
      EXPECT_GE(pixel.second, 5);
      EXPECT_LT(pixel.second, 75);
      seen.insert(pixel);
      ++given;
    }
  }
  EXPECT_EQ(given, 100U * 70U);
  EXPECT_EQ(seen.size(), 100U * 70U);
}

}  // namespace
}  // namespace umbra::device::gpu::backend
