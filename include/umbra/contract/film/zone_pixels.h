// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film of zones: a film that holds only the pixels of its zones, and the
// order in which it holds them. This file owns the film of zones.
//
// The problem. A render node renders some zones of an image, and sends what it
// rendered as a partial film (include/umbra/contract/pass/product_passes.h). A
// film of the whole image holds every pixel of the data window
// (include/umbra/contract/film/film_layout.h). Most of them lie outside the
// render node's zones, and hold a count of 0. At 3840 × 2160 pixels and 48
// bytes per pixel, the whole film takes 398 MB, whatever its zones. With
// sixteen render nodes, each renders about a sixteenth of the image, and would
// send sixteen times the bytes that say something.
//
// The solution. A partial film crosses the network as a film of zones. It
// holds the pixels of the image tiles of its zones, and no other. Its zone
// passes name those zones (include/umbra/contract/film/zone_passes.h), so both
// ends know which pixels it holds. A film of zones has the planes of the whole
// film, in the same order: the count plane, then one plane per var. Each plane
// holds fewer pixels, in this order:
//
// 1. the zones, by their first image tile;
// 2. in a zone, the image tiles by their number
//    (include/umbra/contract/product/image_tiles.h);
// 3. in an image tile, the rows from the top;
// 4. in a row, the pixels from the left.
//
// For example, take a window of 4 × 2 pixels, cut into image tiles of 2 × 2 in
// scanline order. A plane of the whole film holds the pixels 0 to 7, row by
// row. The film of the zone [1, 2), the image tile on the right, holds four of
// them:
//
//   the window          its image tiles       the film of zone [1, 2)
//    0  1 │ 2  3              0 │ 1             2  3  6  7
//    4  5 │ 6  7
//
// With a color of 4 channels, the film of the whole image takes 8 counts and
// 32 means, 40 floats. The film of the zone takes 4 counts and 16 means, 20
// floats.
//
// Runs. The pixels of one row of an image tile lie side by side in a plane of
// the whole film as well. Such a stretch is a run: some pixels, from a first
// one. In the example, the film of the zone is two runs, of the pixels 2 and 3,
// and of the pixels 6 and 7. Whoever moves pixels between a film of zones and a
// whole film moves them run by run:
//
// - a render node reads the runs out of its partial film, to send them
//   (include/umbra/network/protocol/film_sender.h);
// - the coordinator node folds the runs into the product film
//   (include/umbra/contract/film/product_film.h).
//
// FilmImageTiles gives the runs in order. A ZoneWalk says how far a reader has
// come, since a film crosses in chunks, and a chunk may end in the middle of a
// row.

#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// A pixel run: pixels that lie side by side in one row of the data window.
struct PixelRun {
  // The first pixel, as its index in a plane of the whole film
  // (PixelIndexOf).
  base::quantity::PixelIndex first;
  // How many pixels the run holds; 0 for no run.
  base::quantity::PixelCount count;

  // Whether the run holds no pixel.
  [[nodiscard]] bool IsEmpty() const {
    return count == base::quantity::PixelCount();
  }

  friend bool operator==(const PixelRun&, const PixelRun&) = default;
};

// More pixels than a row of an image tile has. A reader that takes at most
// this many gets every pixel run whole.
inline constexpr base::quantity::PixelCount kWholeRow(
    std::numeric_limits<std::uint64_t>::max());

// Is the tag of the zones of a film's zone passes, in their order.
struct FilmZone {
  using Rep = std::uint64_t;
};

// A zone's place among the zones of a film's zone passes, from 0.
using FilmZoneIndex = base::quantity::Index<FilmZone>;

// How far a reader has come through the pixels of a film of zones. A walk
// that is default-made stands at the film's first pixel. FilmImageTiles::Take
// moves it on. It is plain data: a walk of one plane is copied or started
// again for the next.
struct ZoneWalk {
  // The zone it stands in, by its place in the film's zone passes.
  FilmZoneIndex zone;
  // The image tiles of that zone that lie behind it.
  base::quantity::ImageTileCount image_tiles;
  // Where it stands in its image tile, from the image tile's top left: the
  // pixels of its row that lie behind it, and the rows.
  base::math::Vector2i<base::math::Raster> within{0, 0};
};

// The pixels of `window`: its width times its height, and 0 when it is empty.
[[nodiscard]] base::quantity::PixelCount PixelsIn(
    const product::PixelWindow& window);

// The image tiles of one product's data window, as the coordinator node
// numbers them, and the runs of a film of zones over them. It is made once
// per product frame.
class FilmImageTiles {
 public:
  // No image tile: those of a window without pixels.
  FilmImageTiles() = default;
  // The image tiles of `window` in `order`, each of kImageTileSize: the ones
  // that zones name.
  FilmImageTiles(const product::PixelWindow& window,
                 product::ImageTileOrder order);
  // The image tiles of `window` in `order`, each of `image_tile_size` pixels
  // across and down, at least 1 each way. A test cuts a small window into
  // small image tiles with it.
  FilmImageTiles(const product::PixelWindow& window,
                 base::math::Vector2i<base::math::Raster> image_tile_size,
                 product::ImageTileOrder order);

  // How many image tiles the window has.
  [[nodiscard]] base::quantity::ImageTileCount size() const;
  // How many pixels the window has: those of a plane of the whole film.
  [[nodiscard]] base::quantity::PixelCount pixels() const;

  // Whether every zone of `passes` lies within the window's image tiles. A
  // film read from the network may name any zone.
  [[nodiscard]] bool Contains(const ZonePasses& passes) const;

  // How many pixels the film of the zones of `passes` holds in each plane:
  // those of the image tiles of its zones. An image tile at the window's
  // right or bottom edge has fewer pixels than the others. A zone beyond the
  // window's image tiles counts none.
  [[nodiscard]] base::quantity::PixelCount PixelsOf(
      const ZonePasses& passes) const;

  // Takes the next run of the film of the zones of `passes`, from where
  // `walk` stands, and moves `walk` past it. The run holds the rest of the
  // row that the walk stands in, or its first `most` pixels when the row has
  // more. It is empty when `most` is 0, or once the walk has passed the
  // film's last pixel. `walk` is a walk of the same `passes`.
  [[nodiscard]] PixelRun Take(const ZonePasses& passes, ZoneWalk& walk,
                              base::quantity::PixelCount most) const;

 private:
  // The image tile that `walk` stands in, after moving it past the zones and
  // image tiles that hold nothing more. Null once the walk has passed the
  // film's last pixel.
  [[nodiscard]] const product::PixelWindow* UMBRA_NULLABLE
  Settle(const ZonePasses& passes, ZoneWalk& walk) const UMBRA_LIFETIMEBOUND;

  // The data window.
  product::PixelWindow window_;
  // Its image tiles: the image tile numbered n is the element n.
  std::vector<product::PixelWindow> tiles_;
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
