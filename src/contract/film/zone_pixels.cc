// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pixels of a film of zones are counted and walked.
// include/umbra/contract/film/zone_pixels.h explains the film of zones and its
// runs.
//
// 1. The image tiles are numbered once, as the FilmImageTiles is made
//    (product::NumberImageTiles). Each is a rectangle of pixels of the window.
// 2. A walk stands in a zone, at an image tile of it, at a pixel of that image
//    tile. Before each run, Settle moves the walk past what holds nothing
//    more: an image tile whose rows are all behind it, a zone whose image
//    tiles are all behind it, and the image tiles that a zone names beyond the
//    window's.
// 3. Take gives the rest of the walk's row, or as many of its pixels as the
//    caller asks, and moves the walk on: within the row, then to the next row.

#include "umbra/contract/film/zone_pixels.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

// The pixels of `window`, w·h; 0 when it is empty.
base::quantity::PixelCount PixelsIn(const product::PixelWindow& window) {
  return base::quantity::PixelCount(
      static_cast<std::uint64_t>(std::max(window.width(), 0)) *
      static_cast<std::uint64_t>(std::max(window.height(), 0)));
}

}  // namespace

FilmImageTiles::FilmImageTiles(const product::PixelWindow& window,
                               product::ImageTileOrder order)
    : FilmImageTiles(window, product::kImageTileSize, order) {}

FilmImageTiles::FilmImageTiles(
    const product::PixelWindow& window,
    base::math::Vector2i<base::math::Raster> image_tile_size,
    product::ImageTileOrder order)
    : window_(window),
      tiles_(product::NumberImageTiles(window, image_tile_size, order)) {}

base::quantity::ImageTileCount FilmImageTiles::size() const {
  return base::quantity::ImageTileCount(
      static_cast<std::uint32_t>(tiles_.size()));
}

base::quantity::PixelCount FilmImageTiles::pixels() const {
  return PixelsIn(window_);
}

bool FilmImageTiles::Contains(const ZonePasses& passes) const {
  const base::quantity::ImageTileIndex end =
      base::quantity::ImageTileIndex() + size();
  return std::ranges::all_of(passes.zones(), [end](const ZoneCount& held) {
    return held.zone.end <= end;
  });
}

base::quantity::PixelCount FilmImageTiles::PixelsOf(
    const ZonePasses& passes) const {
  base::quantity::PixelCount pixels;
  const std::span<const product::PixelWindow> tiles(tiles_);
  for (const ZoneCount& held : passes.zones()) {
    const std::size_t first =
        std::min(held.zone.first.Position(), tiles.size());
    const std::size_t end = std::min(held.zone.end.Position(), tiles.size());
    for (const product::PixelWindow& tile : tiles.subspan(first, end - first)) {
      pixels += PixelsIn(tile);
    }
  }
  return pixels;
}

const product::PixelWindow* UMBRA_NULLABLE
FilmImageTiles::Settle(const ZonePasses& passes, ZoneWalk& walk) const {
  const std::span<const ZoneCount> zones = passes.zones();
  const std::span<const product::PixelWindow> tiles(tiles_);
  while (walk.zone.Position() < zones.size()) {
    const product::Zone zone = zones.subspan(walk.zone.Position()).front().zone;
    const base::quantity::ImageTileIndex here = zone.first + walk.image_tiles;
    if (here >= zone.end || here.Position() >= tiles.size()) {
      ++walk.zone;
      walk.image_tiles = base::quantity::ImageTileCount();
      continue;
    }
    const product::PixelWindow& tile = tiles.subspan(here.Position()).front();
    if (walk.within.y() < tile.height() && !tile.IsEmpty()) {
      return &tile;
    }
    walk.image_tiles += base::quantity::ImageTileCount(1);
    walk.within = {0, 0};
  }
  return nullptr;
}

PixelRun FilmImageTiles::Take(const ZonePasses& passes, ZoneWalk& walk,
                              base::quantity::PixelCount most) const {
  const product::PixelWindow* const tile = Settle(passes, walk);
  if (tile == nullptr || most == base::quantity::PixelCount()) {
    return {};
  }
  const auto left = static_cast<std::uint64_t>(tile->width() - walk.within.x());
  const std::uint64_t taken = std::min(left, most.Value());
  const PixelRun run{
      .first = PixelIndexOf(window_, tile->first + walk.within),
      .count = base::quantity::PixelCount(taken),
  };
  if (taken == left) {
    walk.within = {0, walk.within.y() + 1};
  } else {
    walk.within = {walk.within.x() + static_cast<std::int32_t>(taken),
                   walk.within.y()};
  }
  return run;
}

}  // namespace umbra::contract::film
