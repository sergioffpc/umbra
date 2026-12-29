// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The image tiles of a product, and the order in which they are numbered. This
// file owns the image tile, its size, the image tile order and the setting
// umbra:imageTileOrder.
//
// Image tiles. A CPU device shares the pixels of a product among its threads.
// It cuts the data window (include/umbra/contract/product/image.h) into small
// squares of kImageTileSize pixels, the image tiles. One thread renders one
// image tile, and then takes another. The last column and the last row of
// image tiles are cut at the window's edge:
//
//   ┌────┬────┬────┬────┬──┐
//   │    │    │    │    │  │     the last column and the last row
//   ├────┼────┼────┼────┼──┤     are cut at the window's edge
//   │    │    │    │    │  │
//   ├────┼────┼────┼────┼──┤
//   │    │    │    │    │  │
//   └────┴────┴────┴────┴──┘
//
// A window of 1920 × 1080 pixels has 120 × 68 image tiles of 16 × 16. The last
// row of them is only 8 pixels high.
//
// The order. The image tiles are numbered along a path through the window, from
// 0. A CPU device hands its threads runs of consecutive numbers, and each
// thread renders its run in order (src/device/cpu/render.h). The path decides
// which image tiles render one after another, and so which textures a device
// needs at the same time, and which part of the image clears first
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md). The stage
// chooses the path with umbra:imageTileOrder on its RenderSettings prim. These
// are the three paths, on a window of 4 × 4 image tiles, numbered from 1:
//
//    hilbert             scanline            spiral
//     1  2 15 16          1  2  3  4          7  8  9 10
//     4  3 14 13          5  6  7  8          6  1  2 11
//     5  8  9 12          9 10 11 12          5  4  3 12
//     6  7 10 11         13 14 15 16         16 15 14 13
//
// - hilbert, the default, follows a Hilbert curve. The curve fills a square by
//   four smaller squares, each filled in the same way, and goes from each
//   square into the next through a side. So the path stays close to where it
//   was, and consecutive image tiles share a side. A window of any size is
//   filled by the generalized Hilbert curve of Jakub Červený ("gilbert",
//   https://github.com/jakubcerveny/gilbert, 2018). It halves the window's
//   longer side, and gives each half an even number of image tiles where it
//   can, so that the path can go on from one half into the next.
// - scanline goes row after row, from the top, each from left to right.
// - spiral starts at the image tile in the middle, and goes around it
//   clockwise, ever further out. On a window that is not square, the spiral
//   skips the places beyond the window.
//
// The image is the same in every order, up to the rounding of floats. Only the
// time and the reads change. include/umbra/contract/product/settings_products.h
// reads the setting.
//
// Zones. The coordinator node hands out the work of a product as zones, each
// with the passes left of its image tiles
// (include/umbra/contract/pass/zone_feed.h). A zone is a
// run of image tiles with consecutive numbers, [first, end). Along the path,
// consecutive image tiles lie side by side, so a zone is one patch of the
// image, and its textures are those of that patch. On a window of 4 × 4 image
// tiles in hilbert order, the zone [4, 8) is the patch of the numbers 5 to 8
// above, in its bottom left corner:
//
//    ·  ·  ·  ·
//    ·  ·  ·  ·
//    5  8  ·  ·
//    6  7  ·  ·
//
// The coordinator node numbers the image tiles of every product with
// kImageTileSize, whatever image tiles a device renders. The zone of the whole
// image holds every image tile, from 0.

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The size of an image tile, in pixels across and down. The size is a balance:
// - a larger image tile is handed out less often, and each hand-out costs time;
// - a smaller image tile keeps its pixels, and the boxes that its rays meet, in
//   the caches close to the core. It also leaves less work to wait for when one
//   image tile takes long.
//
// The value is measured. BM_RenderImageTiles
// (benchmarks/device/cpu/cpu_device_benchmark.cc) renders with image tiles of 8
// to 64 pixels.
inline constexpr base::math::Vector2i<base::math::Raster> kImageTileSize(16,
                                                                         16);

// The path along which the image tiles of a window are numbered (see the
// file's description).
enum class ImageTileOrder : std::uint8_t {
  // A generalized Hilbert curve, from the top left image tile. The default.
  kHilbert,
  // Row after row, from the top, each from left to right.
  kScanline,
  // From the image tile in the middle outwards, clockwise.
  kSpiral,
};

// The attribute of a RenderSettings prim that chooses the image tile order.
inline constexpr std::string_view kImageTileOrderName = "umbra:imageTileOrder";

// The value of umbra:imageTileOrder that names `order`: "hilbert", "scanline"
// or "spiral".
[[nodiscard]] std::string_view ImageTileOrderLabel(ImageTileOrder order);

// The image tiles of `window`, numbered in `order`: the image tile numbered n
// is the element n. Each is `image_tile_size` pixels across and down, except
// those cut at the window's right and bottom edges. Together they cover each
// pixel of the window once. A window without pixels has none. `image_tile_size`
// is at least 1 each way.
[[nodiscard]] std::vector<PixelWindow> NumberImageTiles(
    const PixelWindow& window,
    base::math::Vector2i<base::math::Raster> image_tile_size,
    ImageTileOrder order);

// A zone: the image tiles numbered first to end, end excluded (see the file's
// description).
struct Zone {
  // The zone's first image tile.
  base::quantity::ImageTileIndex first;
  // The image tile after its last.
  base::quantity::ImageTileIndex end;

  // Whether the zone holds no image tile.
  [[nodiscard]] bool IsEmpty() const { return end <= first; }
  // The image tiles the zone holds.
  [[nodiscard]] base::quantity::ImageTileCount size() const {
    return IsEmpty() ? base::quantity::ImageTileCount() : end - first;
  }

  [[nodiscard]] friend bool operator==(Zone left, Zone right) = default;
};

// Whether `one` and `other` share an image tile.
[[nodiscard]] bool IsOverlapping(Zone one, Zone other);

// How many image tiles of kImageTileSize cover `window`. The last column and
// the last row count, cut or not. A window without pixels has none.
[[nodiscard]] base::quantity::ImageTileCount ImageTilesIn(
    const PixelWindow& window);

// The zone of the whole image of `window`: each of its image tiles of
// kImageTileSize, from 0.
[[nodiscard]] Zone WholeImageOf(const PixelWindow& window);

// How many image tiles the first zone of a render node holds, in a run on CPU
// devices, for each pass of it, before the coordinator node knows the render
// node's rate. A device renders a zone with all its threads, one image tile
// each, so 64 image tiles keep a device of 64 threads busy. Once the render
// node sends its first film, the coordinator node sizes its zones by its rate
// (src/coordinator/run/frame_passes.h). A zone of 64 image tiles of 16 × 16 is
// a square of 128 × 128 pixels along the Hilbert path.
inline constexpr base::quantity::ImageTileCount kCpuZoneImageTiles(64);

// How many image tiles a zone of a GPU run holds, the last zone of an image
// excepted. A GPU renders a zone in steps of 16 passes, and each step of all
// the zone's pixels at once, as one wave of paths
// (src/device/gpu/backend/paths.h). A wave holds 2²⁰ paths, and 16 passes of
// 256 image tiles of 16 × 16 pixels are 16 × 256 × 256 = 2²⁰ samples. So a
// step of a whole zone fills one wave. A window of 3840 × 2160 pixels has
// 32,400 image tiles, and 127 zones.
inline constexpr base::quantity::ImageTileCount kGpuZoneImageTiles(256);

// The zones of `image` in order, each of `size` image tiles but the last,
// which holds those left. `size` is at least 1.
[[nodiscard]] std::vector<Zone> ZonesOf(Zone image,
                                        base::quantity::ImageTileCount size);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
