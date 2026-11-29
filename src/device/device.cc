// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tile queue every device takes a render product's tiles from, and the
// out-of-line members of device.h and render_data.h. Devices take tiles in
// batches from one shared counter, and each tile is a block of pixels of
// the data window; see include/umbra/device/device.h.
//
// 1. The queue counts the tiles along each side of the data window,
//    rounding up so that a partial tile covers the right and bottom edges,
//    and allocates one finished flag per tile.
// 2. Devices take tiles with TileQueue::Take, inline in the header.
// 3. TileWindow turns a tile's number back into its pixels: its column and
//    row of tiles from the number, its top left from those, and its bottom
//    right clamped to the window's edge.

#include "umbra/device/device.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"

namespace umbra::device {

std::size_t Primvar::Count() const {
  // A primvar holds either floats or integers, `components` per value; a
  // primvar with no components holds no value.
  const std::size_t numbers = floats.size() + integers.size();
  return components == 0 ? 0 : numbers / components;
}

namespace {

// The tiles along a side of `pixels` pixels: ⌈pixels / kTileSize⌉, and 0
// for an empty side.
std::uint64_t TilesAlong(std::int32_t pixels) {
  return pixels <= 0
             ? 0
             : (static_cast<std::uint64_t>(pixels) + kTileSize - 1) / kTileSize;
}

}  // namespace

TileQueue::TileQueue(const PixelWindow& window,
                     core::ProgressPhase* UMBRA_NULLABLE progress)
    : window_(window),
      columns_(TilesAlong(window.width())),
      count_(columns_ * TilesAlong(window.height())),
      progress_(progress),
      finished_(static_cast<std::size_t>(count_)) {}

std::uint64_t TileQueue::taken() const {
  return std::min(next_.load(std::memory_order_relaxed), count_);
}

PixelWindow TileQueue::TileWindow(std::uint64_t tile) const
    [[clang::nonblocking]] {
  // Tiles are numbered row by row, so a tile's number is row · columns_ +
  // column.
  const auto column = static_cast<std::int32_t>(tile % columns_);
  const auto row = static_cast<std::int32_t>(tile / columns_);
  const std::int32_t x_min = window_.x_min + (column * kTileSize);
  const std::int32_t y_min = window_.y_min + (row * kTileSize);
  // The last tile of a row or a column stops at the window's edge.
  return {
      .x_min = x_min,
      .y_min = y_min,
      .x_end = std::min(x_min + kTileSize, window_.x_end),
      .y_end = std::min(y_min + kTileSize, window_.y_end),
  };
}

Device::~Device() = default;

}  // namespace umbra::device
