// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the numbering of a data window's image tiles
// (include/umbra/contract/product/image_tiles.h).
//
// Each order must number every image tile once, on windows of any shape: a
// square of a power of two, windows of other sizes, a window one image tile
// high or wide, and windows whose last image tiles the edge cuts. The small
// grids of docs/adr/0088 are the expected numbers of each order. A Hilbert
// path also steps from each image tile to one that shares a side with it, on
// every window up to 40 × 40 image tiles.
//
// A zone is checked against image tiles counted by hand: the whole image of
// 1920 × 1080 pixels is 120 × 68 image tiles, and two zones overlap only when
// they share an image tile.

#include "umbra/contract/product/image_tiles.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::product {
namespace {

// Image tiles of 1 pixel, so that each pixel of a window is one image tile,
// and a window's size counts image tiles.
constexpr base::math::Vector2i<base::math::Raster> kOnePixel(1, 1);

// A window from (0, 0) of `columns` × `rows` pixels.
PixelWindow WindowOf(std::int32_t columns, std::int32_t rows) {
  return {.first = {0, 0}, .end = {columns, rows}};
}

// The number of each image tile of 1 pixel of a `columns` × `rows` window,
// from 1, row by row from the top: as docs/adr/0088 draws a grid.
std::vector<std::vector<std::int32_t>> DrawnNumbers(std::int32_t columns,
                                                    std::int32_t rows,
                                                    ImageTileOrder order) {
  std::vector<std::vector<std::int32_t>> grid(
      static_cast<std::size_t>(rows),
      std::vector<std::int32_t>(static_cast<std::size_t>(columns)));
  std::int32_t number = 1;
  for (const PixelWindow& image_tile :
       NumberImageTiles(WindowOf(columns, rows), kOnePixel, order)) {
    grid.at(static_cast<std::size_t>(image_tile.first.y()))
        .at(static_cast<std::size_t>(image_tile.first.x())) = number++;
  }
  return grid;
}

// Each image tile of `numbered` is within `window` and has a pixel. Together
// they cover each pixel of `window` once.
void ExpectEachPixelOnce(const std::vector<PixelWindow>& numbered,
                         const PixelWindow& window) {
  std::set<std::pair<std::int32_t, std::int32_t>> covered;
  std::size_t pixels = 0;
  for (const PixelWindow& image_tile : numbered) {
    ASSERT_FALSE(image_tile.IsEmpty());
    ASSERT_GE(image_tile.first.x(), window.first.x());
    ASSERT_GE(image_tile.first.y(), window.first.y());
    ASSERT_LE(image_tile.end.x(), window.end.x());
    ASSERT_LE(image_tile.end.y(), window.end.y());
    for (std::int32_t y = image_tile.first.y(); y < image_tile.end.y(); ++y) {
      for (std::int32_t x = image_tile.first.x(); x < image_tile.end.x(); ++x) {
        covered.emplace(x, y);
        ++pixels;
      }
    }
  }
  const auto expected = static_cast<std::size_t>(window.width()) *
                        static_cast<std::size_t>(window.height());
  EXPECT_EQ(pixels, expected);
  EXPECT_EQ(covered.size(), expected);
}

// The three orders, each named for a trace.
const std::vector<std::pair<ImageTileOrder, std::string>>& Orders() {
  static const auto* const kOrders =
      new std::vector<std::pair<ImageTileOrder, std::string>>{
          {ImageTileOrder::kHilbert, "hilbert"},
          {ImageTileOrder::kScanline, "scanline"},
          {ImageTileOrder::kSpiral, "spiral"},
  };
  return *kOrders;
}

// Rows go from the top, left to right, as ADR 0088 draws them.
TEST(NumberImageTilesTest, NumbersRowsFromTheTopLeftToRight) {
  EXPECT_EQ(
      DrawnNumbers(4, 4, ImageTileOrder::kScanline),
      (std::vector<std::vector<std::int32_t>>{
          {1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}, {13, 14, 15, 16}}));
}

// The Hilbert path of a square of 4 starts at the top left and ends at the
// top right, as ADR 0088 draws it.
TEST(NumberImageTilesTest, NumbersAHilbertPathFromTheTopLeft) {
  EXPECT_EQ(
      DrawnNumbers(4, 4, ImageTileOrder::kHilbert),
      (std::vector<std::vector<std::int32_t>>{
          {1, 2, 15, 16}, {4, 3, 14, 13}, {5, 8, 9, 12}, {6, 7, 10, 11}}));
}

// The spiral starts in the middle, goes right, and turns clockwise, as ADR
// 0088 draws it.
TEST(NumberImageTilesTest, NumbersASpiralFromTheMiddle) {
  EXPECT_EQ(
      DrawnNumbers(4, 4, ImageTileOrder::kSpiral),
      (std::vector<std::vector<std::int32_t>>{
          {7, 8, 9, 10}, {6, 1, 2, 11}, {5, 4, 3, 12}, {16, 15, 14, 13}}));
}

// A spiral on a window wider than high skips the places beyond the window,
// and goes on where the window is.
TEST(NumberImageTilesTest, SkipsThePlacesBeyondAWideWindowInASpiral) {
  EXPECT_EQ(DrawnNumbers(5, 2, ImageTileOrder::kSpiral),
            (std::vector<std::vector<std::int32_t>>{{10, 6, 1, 2, 7},
                                                    {9, 5, 4, 3, 8}}));
}

// Every order covers each pixel once, on windows of many shapes. The
// windows do not start at 0, as with overscan, and image tiles of 16 × 16
// do not divide them.
TEST(NumberImageTilesTest, CoversEachPixelOnceInEveryOrder) {
  const std::vector<std::pair<std::int32_t, std::int32_t>> sizes = {
      {64, 64}, {100, 37}, {16, 200}, {200, 16}, {5, 3},
      {1, 1},   {17, 1},   {1, 33},   {385, 217}};
  for (const auto& [order, name] : Orders()) {
    for (const auto& [width, height] : sizes) {
      SCOPED_TRACE(name + " " + std::to_string(width) + " × " +
                   std::to_string(height));
      const PixelWindow window{.first = {-7, -3},
                               .end = {width - 7, height - 3}};
      ExpectEachPixelOnce(NumberImageTiles(window, {16, 16}, order), window);
    }
  }
}

// The image tiles at the right and bottom edges are cut there. The others
// have the full size.
TEST(NumberImageTilesTest, CutsTheLastImageTilesAtTheEdges) {
  const PixelWindow window{.first = {0, 0}, .end = {20, 10}};
  std::multiset<std::pair<std::int32_t, std::int32_t>> sizes;
  for (const PixelWindow& image_tile :
       NumberImageTiles(window, {8, 8}, ImageTileOrder::kScanline)) {
    sizes.emplace(image_tile.width(), image_tile.height());
  }
  EXPECT_EQ(sizes, (std::multiset<std::pair<std::int32_t, std::int32_t>>{
                       {8, 8}, {8, 8}, {4, 8}, {8, 2}, {8, 2}, {4, 2}}));
}

// A window without pixels has no image tile.
TEST(NumberImageTilesTest, NumbersNoImageTileOfAnEmptyWindow) {
  for (const auto& [order, name] : Orders()) {
    SCOPED_TRACE(name);
    EXPECT_TRUE(NumberImageTiles(WindowOf(0, 5), kOnePixel, order).empty());
    EXPECT_TRUE(NumberImageTiles(WindowOf(5, 0), kOnePixel, order).empty());
  }
}

// In Hilbert order, each image tile shares a side with the one before it, on
// every window of up to 40 × 40 image tiles. That holds on windows one image
// tile wide or high, and on windows of odd sides, whatever the side that is
// longer.
TEST(NumberImageTilesTest, StepsToANeighborInHilbertOrder) {
  for (std::int32_t columns = 1; columns <= 40; ++columns) {
    for (std::int32_t rows = 1; rows <= 40; ++rows) {
      const std::vector<PixelWindow> numbered = NumberImageTiles(
          WindowOf(columns, rows), kOnePixel, ImageTileOrder::kHilbert);
      ASSERT_EQ(numbered.size(), static_cast<std::size_t>(columns * rows));
      for (std::size_t next = 1; next < numbered.size(); ++next) {
        const auto step = numbered.at(next).first - numbered.at(next - 1).first;
        ASSERT_EQ(std::abs(step.x()) + std::abs(step.y()), 1)
            << columns << " × " << rows << ", image tile " << next;
      }
    }
  }
}

// The whole image is one zone of every image tile, from 0: 120 × 68 of them
// for 1920 × 1080 pixels, whose last row is cut. A window that starts away
// from (0, 0) counts its own image tiles, and an empty one has none.
TEST(ZoneTest, TheWholeImageHoldsEveryImageTile) {
  const Zone whole = WholeImageOf(WindowOf(1920, 1080));
  EXPECT_EQ(whole.first, base::quantity::ImageTileIndex(0));
  EXPECT_EQ(whole.end, base::quantity::ImageTileIndex(120 * 68));
  EXPECT_EQ(whole.size(), base::quantity::ImageTileCount(8160));
  EXPECT_EQ(ImageTilesIn({.first = {8, 8}, .end = {40, 24}}),
            base::quantity::ImageTileCount(2));
  EXPECT_TRUE(WholeImageOf(WindowOf(0, 1080)).IsEmpty());
}

// The zones of an image follow one another from its first image tile to its
// last, each of 64 image tiles but the last: 8160 image tiles make 127 zones of
// 64 and one of 32. An empty image has no zone.
TEST(ZoneTest, CutsAnImageIntoZonesOfAFewImageTiles) {
  const std::vector<Zone> zones =
      ZonesOf(WholeImageOf(WindowOf(1920, 1080)), kCpuZoneImageTiles);
  ASSERT_EQ(zones.size(), 128U);
  EXPECT_EQ(zones.front().first, base::quantity::ImageTileIndex(0));
  EXPECT_EQ(zones.front().end, base::quantity::ImageTileIndex(64));
  EXPECT_EQ(zones.at(1).first, base::quantity::ImageTileIndex(64));
  EXPECT_EQ(zones.back().first, base::quantity::ImageTileIndex(8128));
  EXPECT_EQ(zones.back().end, base::quantity::ImageTileIndex(8160));
  EXPECT_TRUE(
      ZonesOf(WholeImageOf(WindowOf(0, 1080)), kCpuZoneImageTiles).empty());
}

// A GPU takes zones of 256 image tiles: 8160 image tiles make 31 zones of 256
// and one of 224.
TEST(ZoneTest, CutsTheLargerZonesOfAGpu) {
  const std::vector<Zone> zones =
      ZonesOf(WholeImageOf(WindowOf(1920, 1080)), kGpuZoneImageTiles);
  ASSERT_EQ(zones.size(), 32U);
  EXPECT_EQ(zones.front().end, base::quantity::ImageTileIndex(256));
  EXPECT_EQ(zones.at(1).first, base::quantity::ImageTileIndex(256));
  EXPECT_EQ(zones.back().first, base::quantity::ImageTileIndex(7936));
  EXPECT_EQ(zones.back().end, base::quantity::ImageTileIndex(8160));
}

// Two zones overlap when they share an image tile. Zones that touch, an empty
// zone, and zones far apart do not.
TEST(ZoneTest, IsOverlappingWhenAnImageTileIsShared) {
  const auto zone = [](std::uint32_t first, std::uint32_t end) {
    return Zone{.first = base::quantity::ImageTileIndex(first),
                .end = base::quantity::ImageTileIndex(end)};
  };
  EXPECT_TRUE(IsOverlapping(zone(0, 8), zone(7, 9)));
  EXPECT_TRUE(IsOverlapping(zone(2, 3), zone(0, 8)));
  EXPECT_FALSE(IsOverlapping(zone(0, 8), zone(8, 16)));
  EXPECT_FALSE(IsOverlapping(zone(0, 8), zone(4, 4)));
  EXPECT_FALSE(IsOverlapping(zone(20, 30), zone(0, 8)));
}

}  // namespace
}  // namespace umbra::contract::product
