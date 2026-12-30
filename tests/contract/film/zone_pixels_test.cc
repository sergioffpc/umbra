// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the film of zones (include/umbra/contract/film/zone_pixels.h): which
// pixels a film of some zones holds, and in which order. The tests check these
// properties:
//
// 1. A film of zones holds the pixels of the image tiles of its zones: zone by
//    zone, image tile by image tile, row by row.
// 2. A run never leaves its row, and a reader may take a row in pieces.
// 3. An image tile cut at the window's edge counts the pixels it has.
// 4. The film of the whole image holds every pixel once.
// 5. FilmImageTiles says whether a film's zones lie within the image.
//
// The window is 5 × 4 pixels, cut into image tiles of 2 × 2 in scanline order.
// The last column of image tiles is one pixel wide:
//
//   pixels                 image tiles
//    0  1 │ 2  3 │ 4         0 │ 1 │ 2
//    5  6 │ 7  8 │ 9
//   ──────┼──────┼───       ───┼───┼───
//   10 11 │12 13 │14         3 │ 4 │ 5
//   15 16 │17 18 │19

#include "umbra/contract/film/zone_pixels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using ::umbra::base::quantity::PassCount;
using ::umbra::base::quantity::PixelCount;

// The window of the file's description.
constexpr product::PixelWindow kWindow{.first = {0, 0}, .end = {5, 4}};

// Its image tiles, of 2 × 2 pixels, numbered row after row.
FilmImageTiles ImageTiles() {
  return {kWindow, {2, 2}, product::ImageTileOrder::kScanline};
}

// The zone of image tiles [first, end).
constexpr product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The pixels of the film of the zones of `passes`, in its order, read in runs
// of at most `most` pixels.
std::vector<std::uint64_t> PixelsOf(const FilmImageTiles& tiles,
                                    const ZonePasses& passes,
                                    PixelCount most = kWholeRow) {
  std::vector<std::uint64_t> pixels;
  ZoneWalk walk;
  for (PixelRun run = tiles.Take(passes, walk, most); !run.IsEmpty();
       run = tiles.Take(passes, walk, most)) {
    for (std::uint64_t pixel = 0; pixel < run.count.Value(); ++pixel) {
      pixels.push_back(run.first.Value() + pixel);
    }
  }
  return pixels;
}

// A film of zones holds its zones in order, and each image tile row by row.
// The film holds the image tile 1, then the image tiles 3 and 4.
TEST(ZonePixelsTest, HoldsThePixelsOfItsZonesImageTileByImageTile) {
  const FilmImageTiles tiles = ImageTiles();
  ZonePasses passes(ZoneOf(1, 2), PassCount(4));
  passes.Add(ZoneOf(3, 5), PassCount(8));
  const std::vector<std::uint64_t> expected = {2,  3,  7,  8,  10, 11,
                                               15, 16, 12, 13, 17, 18};
  EXPECT_EQ(PixelsOf(tiles, passes), expected);
  EXPECT_EQ(tiles.PixelsOf(passes), PixelCount(12));
}

// A run is one row of an image tile, whole when the reader takes that much.
TEST(ZonePixelsTest, ARunIsOneRowOfAnImageTile) {
  const FilmImageTiles tiles = ImageTiles();
  const ZonePasses passes(ZoneOf(0, 2), PassCount(1));
  ZoneWalk walk;
  const std::vector<PixelRun> expected = {
      {.first = base::quantity::PixelIndex(0), .count = PixelCount(2)},
      {.first = base::quantity::PixelIndex(5), .count = PixelCount(2)},
      {.first = base::quantity::PixelIndex(2), .count = PixelCount(2)},
      {.first = base::quantity::PixelIndex(7), .count = PixelCount(2)},
  };
  for (const PixelRun& run : expected) {
    EXPECT_EQ(tiles.Take(passes, walk, kWholeRow), run);
  }
  EXPECT_TRUE(tiles.Take(passes, walk, kWholeRow).IsEmpty());
  EXPECT_TRUE(tiles.Take(passes, walk, kWholeRow).IsEmpty());
}

// A reader that takes a row in pieces gets the same pixels, in the same
// order. A reader that asks for no pixel gets none, and stays where it was.
TEST(ZonePixelsTest, ARowTakenInPiecesGivesTheSamePixels) {
  const FilmImageTiles tiles = ImageTiles();
  ZonePasses passes(ZoneOf(0, 1), PassCount(1));
  passes.Add(ZoneOf(2, 6), PassCount(2));
  EXPECT_EQ(PixelsOf(tiles, passes, PixelCount(1)), PixelsOf(tiles, passes));

  ZoneWalk walk;
  EXPECT_TRUE(tiles.Take(passes, walk, PixelCount(0)).IsEmpty());
  EXPECT_EQ(tiles.Take(passes, walk, PixelCount(1)).first,
            base::quantity::PixelIndex(0));
}

// An image tile cut at the window's edge has the pixels left. The image tile
// 2 is one pixel wide, so it holds the pixels 4 and 9.
TEST(ZonePixelsTest, AnImageTileCutAtTheEdgeHoldsThePixelsItHas) {
  const FilmImageTiles tiles = ImageTiles();
  const ZonePasses passes(ZoneOf(2, 3), PassCount(1));
  EXPECT_EQ(PixelsOf(tiles, passes), (std::vector<std::uint64_t>{4, 9}));
  EXPECT_EQ(tiles.PixelsOf(passes), PixelCount(2));
}

// The film of the whole image holds every pixel of the window, once.
TEST(ZonePixelsTest, TheFilmOfTheWholeImageHoldsEveryPixelOnce) {
  const FilmImageTiles tiles = ImageTiles();
  EXPECT_EQ(tiles.size(), base::quantity::ImageTileCount(6));
  EXPECT_EQ(tiles.pixels(), PixelCount(20));
  const ZonePasses passes(ZoneOf(0, 6), PassCount(1));
  EXPECT_EQ(tiles.PixelsOf(passes), PixelCount(20));
  std::vector<std::uint64_t> pixels = PixelsOf(tiles, passes);
  std::ranges::sort(pixels);
  std::vector<std::uint64_t> every(20);
  std::ranges::generate(every,
                        [next = std::uint64_t{0}]() mutable { return next++; });
  EXPECT_EQ(pixels, every);
}

// A film may name its zones in any image tile order: the film of the same
// zone holds other pixels when the image tiles are numbered along another
// path. In hilbert order, the path of this window starts down its left side.
TEST(ZonePixelsTest, FollowsTheImageTileOrder) {
  const FilmImageTiles scanline = ImageTiles();
  const FilmImageTiles hilbert(kWindow, {2, 2},
                               product::ImageTileOrder::kHilbert);
  const ZonePasses passes(ZoneOf(1, 2), PassCount(1));
  const std::vector<product::PixelWindow> numbered = product::NumberImageTiles(
      kWindow, {2, 2}, product::ImageTileOrder::kHilbert);
  const product::PixelWindow& second = numbered.at(1);
  ASSERT_FALSE(second.IsEmpty());
  const std::vector<std::uint64_t> pixels = PixelsOf(hilbert, passes);
  ASSERT_FALSE(pixels.empty());
  EXPECT_EQ(pixels.front(),
            (static_cast<std::uint64_t>(second.first.y()) * 5U) +
                static_cast<std::uint64_t>(second.first.x()));
  EXPECT_EQ(PixelsOf(scanline, passes).front(), 2U);
}

// FilmImageTiles says whether the zones of a film lie within the image. A zone
// that ends past the last image tile does not, and its image tiles beyond
// the window hold no pixel.
TEST(ZonePixelsTest, SaysWhetherAFilmsZonesLieWithinTheImage) {
  const FilmImageTiles tiles = ImageTiles();
  EXPECT_TRUE(tiles.Contains(ZonePasses()));
  EXPECT_TRUE(tiles.Contains(ZonePasses(ZoneOf(0, 6), PassCount(1))));
  const ZonePasses beyond(ZoneOf(5, 8), PassCount(1));
  EXPECT_FALSE(tiles.Contains(beyond));
  EXPECT_EQ(tiles.PixelsOf(beyond), PixelCount(2));
  EXPECT_EQ(PixelsOf(tiles, beyond), (std::vector<std::uint64_t>{14, 19}));
}

// A window without pixels has no image tile, and its films hold no pixel.
TEST(ZonePixelsTest, AWindowWithoutPixelsHasNoImageTile) {
  const FilmImageTiles none;
  EXPECT_EQ(none.size(), base::quantity::ImageTileCount());
  EXPECT_EQ(none.pixels(), PixelCount());
  const ZonePasses passes(ZoneOf(0, 1), PassCount(1));
  EXPECT_FALSE(none.Contains(passes));
  ZoneWalk walk;
  EXPECT_TRUE(none.Take(passes, walk, kWholeRow).IsEmpty());
}

}  // namespace
}  // namespace umbra::contract::film
