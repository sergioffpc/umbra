// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the image tiles of a window are numbered.
// include/umbra/contract/product/image_tiles.h explains image tiles and the
// three orders.
//
// 1. Count the image tiles across and down the window: its grid.
// 2. List the cells of the grid in the order's path. A cell is a column and a
//    row of the grid, counted from the top left.
// 3. Turn each cell into the pixels of its image tile, cut at the window's
//    right and bottom edges.
//
// The Hilbert path. The generalized Hilbert curve fills a rectangle of the grid
// from one corner to the next corner along its major side. Two vectors describe
// the rectangle: the major one, a, which the path goes along, and the minor
// one, b, across it. Each has the rectangle's length on its side, in cells, and
// points away from the corner where the path starts:
//
//   start ──── a ────▶
//     │ ┌───────────────┐
//     b │               │
//     │ │               │
//     ▼ └───────────────┘
//
// A rectangle one cell thin is a line, which the path fills from end to end.
// Any other is split, and its parts are filled one after another, each by its
// own corners:
//
// - A long rectangle, more than 3/2 times as long as it is wide, splits in two
//   halves along a. The path fills the first, and goes on into the second.
// - Another splits in three. Part 1 is the first half of a, over the first
//   half of b, which the path fills along b. Part 2 is the rest of b, over the
//   whole of a, which it fills along a. Part 3 is the second half of a, over
//   the first half of b, which it fills back along b, towards the start's side.
//
//     long                     the others, with a to the right
//     ┌─────────┬─────────┐    ┌─────────┬─────────┐
//     │  1 ──▶  │  2 ──▶  │    │   1 ▼   │   3 ▲   │
//     └─────────┴─────────┘    ├─────────┴─────────┤
//                              │       2 ──▶       │
//                              └───────────────────┘
//
// A part whose length is odd where an even one fits is made one cell longer,
// so that its path ends beside the start of the next part. With that, every
// step of the path goes to a cell that shares a side with the last one. One
// shape is left: a whole window whose side along a has an odd length, and the
// other side an even one. No path that starts and ends at the two corners of
// one side can step to a neighbor each time there. So on such a window the
// path goes along the other side.
//
// The recursion runs on a stack of its own, the parts still to fill, rather
// than on the call stack.

#include "umbra/contract/product/image_tiles.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::product {
namespace {

// A cell of a window's grid of image tiles: its column and its row, from the
// top left image tile.
struct Cell {
  std::int32_t column = 0;
  std::int32_t row = 0;
};

// The image tiles across and down a window, at least 1 each way.
struct Grid {
  std::int32_t columns = 0;
  std::int32_t rows = 0;

  // The cells of the grid.
  [[nodiscard]] std::size_t cells() const {
    return static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows);
  }

  // Whether `cell` lies within the grid.
  [[nodiscard]] bool Contains(const Cell& cell) const {
    return cell.column >= 0 && cell.column < columns && cell.row >= 0 &&
           cell.row < rows;
  }
};

// The number of image tiles `image_tile_size` pixels long that cover `pixels`
// pixels. The last image tile covers pixels only in part when `image_tile_size`
// does not divide them. It is 0 for no pixel.
std::int32_t ImageTilesAcross(std::int32_t pixels,
                              std::int32_t image_tile_size) {
  return pixels <= 0 ? 0 : ((pixels - 1) / image_tile_size) + 1;
}

// The pixels of the image tile at `cell` of the grid over `window`, of size
// `image_tile_size`. The image tile is cut at the window's right and bottom
// edges.
PixelWindow ImageTileAt(
    const PixelWindow& window,
    const base::math::Vector2i<base::math::Raster>& image_tile_size,
    const Cell& cell) {
  const base::math::Point2i<base::math::Raster> first =
      window.first +
      base::math::Vector2i<base::math::Raster>(
          cell.column * image_tile_size.x(), cell.row * image_tile_size.y());
  const base::math::Vector2i<base::math::Raster> left = window.end - first;
  return {
      .first = first,
      .end = first + base::math::Vector2i<base::math::Raster>(
                         std::min(image_tile_size.x(), left.x()),
                         std::min(image_tile_size.y(), left.y())),
  };
}

// The cells of `grid`, row after row from the top.
std::vector<Cell> RowCells(const Grid& grid) {
  std::vector<Cell> cells;
  cells.reserve(grid.cells());
  for (std::int32_t row = 0; row < grid.rows; ++row) {
    for (std::int32_t column = 0; column < grid.columns; ++column) {
      cells.push_back({.column = column, .row = row});
    }
  }
  return cells;
}

// The cells of a grid along a spiral, from the cell in the middle. The spiral
// goes right, down, left and up in turn. Its legs grow by one cell every two
// turns: 1, 1, 2, 2, 3, 3... It walks over the places beyond the grid, and
// lists only the cells within it.
class Spiral {
 public:
  explicit Spiral(const Grid& grid)
      : grid_(grid),
        place_{
            .column = (grid.columns - 1) / 2,
            .row = (grid.rows - 1) / 2,
        } {
    cells_.reserve(grid.cells());
    cells_.push_back(place_);
  }

  // The cells of the grid, in the spiral's order.
  std::vector<Cell> Walk() && {
    constexpr std::array kWays{
        Cell{.column = 1, .row = 0},
        Cell{.column = 0, .row = 1},
        Cell{.column = -1, .row = 0},
        Cell{.column = 0, .row = -1},
    };
    for (std::size_t leg = 0; cells_.size() < grid_.cells(); ++leg) {
      WalkLeg(kWays.at(leg % kWays.size()),
              static_cast<std::int32_t>(leg / 2) + 1);
    }
    return std::move(cells_);
  }

 private:
  // Walks `steps` cells the way `way` points, and lists those within the grid.
  void WalkLeg(const Cell& way, std::int32_t steps) {
    for (std::int32_t step = 0; step < steps; ++step) {
      place_ = {
          .column = place_.column + way.column,
          .row = place_.row + way.row,
      };
      if (grid_.Contains(place_)) {
        cells_.push_back(place_);
      }
    }
  }

  // The grid the spiral walks over.
  Grid grid_;
  // Where the spiral is.
  Cell place_;
  // The cells listed so far.
  std::vector<Cell> cells_;
};

// A rectangle of the grid that the Hilbert path fills: its starting corner,
// and its major and minor vectors (see the file's description).
struct Part {
  Cell start;
  Cell major;
  Cell minor;
};

// -1, 0 or 1, by the sign of `value`.
std::int32_t SignOf(std::int32_t value) {
  if (value == 0) {
    return 0;
  }
  return value > 0 ? 1 : -1;
}

// `value` halved, rounded down: -3 gives -2.
std::int32_t HalfDown(std::int32_t value) {
  return value >= 0 ? value / 2 : -((1 - value) / 2);
}

// The length of `vector`, which goes along one side of the grid.
std::int32_t LengthOf(const Cell& vector) {
  return std::abs(vector.column + vector.row);
}

// `vector`, one cell long, the way it points.
Cell UnitOf(const Cell& vector) {
  return {.column = SignOf(vector.column), .row = SignOf(vector.row)};
}

Cell operator+(const Cell& lhs, const Cell& rhs) {
  return {.column = lhs.column + rhs.column, .row = lhs.row + rhs.row};
}

Cell operator-(const Cell& lhs, const Cell& rhs) {
  return {.column = lhs.column - rhs.column, .row = lhs.row - rhs.row};
}

Cell operator-(const Cell& cell) {
  return {.column = -cell.column, .row = -cell.row};
}

Cell operator*(const Cell& cell, std::int32_t factor) {
  return {.column = cell.column * factor, .row = cell.row * factor};
}

// `vector` halved, rounded down, and made one cell longer when its half is
// odd and `length`, the whole, is above 2.
Cell EvenHalfOf(const Cell& vector, std::int32_t length) {
  const Cell half{
      .column = HalfDown(vector.column),
      .row = HalfDown(vector.row),
  };
  return LengthOf(half) % 2 != 0 && length > 2 ? half + UnitOf(vector) : half;
}

// A line of cells: from `start`, `length` cells, each `step` from the last.
struct Line {
  Cell start;
  Cell step;
  std::int32_t length = 0;
};

// The cells of `part`, one cell thin, from its start along its longer
// vector.
Line LineOf(const Part& part) {
  const Cell along = LengthOf(part.minor) == 1 ? part.major : part.minor;
  return {
      .start = part.start,
      .step = UnitOf(along),
      .length = LengthOf(along),
  };
}

// The parts that a part splits into, in the order the path fills them.
struct Parts {
  std::array<Part, 3> parts{};
  std::size_t count = 0;
};

// `part`, a long rectangle, split in two halves along a (see the file's
// description).
Parts SplitInTwo(const Part& part) {
  const Cell half = EvenHalfOf(part.major, LengthOf(part.major));
  return {
      .parts =
          {
              Part{.start = part.start, .major = half, .minor = part.minor},
              Part{
                  .start = part.start + half,
                  .major = part.major - half,
                  .minor = part.minor,
              },
          },
      .count = 2,
  };
}

// `part` split in three: parts 1 and 3 over the first half of b, and part 2
// over the rest (see the file's description).
Parts SplitInThree(const Part& part) {
  const Cell half_major{
      .column = HalfDown(part.major.column),
      .row = HalfDown(part.major.row),
  };
  const Cell half_minor = EvenHalfOf(part.minor, LengthOf(part.minor));
  return {
      .parts =
          {
              Part{
                  .start = part.start,
                  .major = half_minor,
                  .minor = half_major,
              },
              Part{
                  .start = part.start + half_minor,
                  .major = part.major,
                  .minor = part.minor - half_minor,
              },
              Part{
                  .start = part.start + (part.major - UnitOf(part.major)) +
                           (half_minor - UnitOf(part.minor)),
                  .major = -half_minor,
                  .minor = -(part.major - half_major),
              },
          },
      .count = 3,
  };
}

// The parts that `part` splits into: two when it is more than 3/2 times as
// long as it is wide, and three otherwise.
Parts SplitOf(const Part& part) {
  if (2 * LengthOf(part.major) > 3 * LengthOf(part.minor)) {
    return SplitInTwo(part);
  }
  return SplitInThree(part);
}

// The first part of `grid`'s Hilbert path: the whole grid, along its longer
// side, from the top left. When that side has an odd length and the other an
// even one, the path goes along the other side, which lets it step to a
// neighbor each time.
Part WholeGrid(const Grid& grid) {
  const Cell across{.column = grid.columns, .row = 0};
  const Cell down{.column = 0, .row = grid.rows};
  bool along_rows = grid.columns >= grid.rows;
  const std::int32_t length = along_rows ? grid.columns : grid.rows;
  const std::int32_t width = along_rows ? grid.rows : grid.columns;
  if (length % 2 != 0 && width % 2 == 0) {
    along_rows = !along_rows;
  }
  if (along_rows) {
    return {.start = {}, .major = across, .minor = down};
  }
  return {.start = {}, .major = down, .minor = across};
}

// The cells of a grid along its generalized Hilbert path. The parts still to
// fill wait on a stack, the next on top.
class HilbertPath {
 public:
  explicit HilbertPath(const Grid& grid) : stack_{WholeGrid(grid)} {
    cells_.reserve(grid.cells());
  }

  // The cells of the grid, in the path's order.
  std::vector<Cell> Walk() && {
    while (!stack_.empty()) {
      const Part part = stack_.back();
      stack_.pop_back();
      if (LengthOf(part.major) == 1 || LengthOf(part.minor) == 1) {
        FillLine(LineOf(part));
      } else {
        PushSplit(SplitOf(part));
      }
    }
    return std::move(cells_);
  }

 private:
  // Lists the cells of `line`.
  void FillLine(const Line& line) {
    for (std::int32_t step = 0; step < line.length; ++step) {
      cells_.push_back(line.start + (line.step * step));
    }
  }

  // Pushes the parts of `split` onto the stack, the last first, so that the
  // first is filled first.
  void PushSplit(const Parts& split) {
    for (std::size_t next = split.count; next > 0; --next) {
      stack_.push_back(split.parts.at(next - 1));
    }
  }

  // The parts still to fill.
  std::vector<Part> stack_;
  // The cells listed so far.
  std::vector<Cell> cells_;
};

// The cells of `grid` in `order`.
std::vector<Cell> CellsInOrder(const Grid& grid, ImageTileOrder order) {
  switch (order) {
    case ImageTileOrder::kHilbert:
      return HilbertPath(grid).Walk();
    case ImageTileOrder::kScanline:
      return RowCells(grid);
    case ImageTileOrder::kSpiral:
      return Spiral(grid).Walk();
  }
  return RowCells(grid);
}

}  // namespace

std::string_view ImageTileOrderLabel(ImageTileOrder order) {
  switch (order) {
    case ImageTileOrder::kHilbert:
      return "hilbert";
    case ImageTileOrder::kScanline:
      return "scanline";
    case ImageTileOrder::kSpiral:
      return "spiral";
  }
  return "hilbert";
}

std::vector<PixelWindow> NumberImageTiles(
    const PixelWindow& window,
    base::math::Vector2i<base::math::Raster> image_tile_size,
    ImageTileOrder order) {
  UMBRA_ASSERT(image_tile_size.x() > 0 && image_tile_size.y() > 0,
               "an image tile is kImageTileSize, or a size its maker chose, "
               "which is at least 1 each way");
  const Grid grid{
      .columns = ImageTilesAcross(window.width(), image_tile_size.x()),
      .rows = ImageTilesAcross(window.height(), image_tile_size.y()),
  };
  std::vector<PixelWindow> image_tiles;
  if (grid.cells() == 0) {
    return image_tiles;
  }
  image_tiles.reserve(grid.cells());
  for (const Cell& cell : CellsInOrder(grid, order)) {
    image_tiles.push_back(ImageTileAt(window, image_tile_size, cell));
  }
  return image_tiles;
}

bool IsOverlapping(Zone one, Zone other) {
  return !one.IsEmpty() && !other.IsEmpty() && one.first < other.end &&
         other.first < one.end;
}

base::quantity::ImageTileCount ImageTilesIn(const PixelWindow& window) {
  const std::int32_t columns =
      ImageTilesAcross(window.width(), kImageTileSize.x());
  const std::int32_t rows =
      ImageTilesAcross(window.height(), kImageTileSize.y());
  // An image of 65,536 × 65,536 pixels has 2²⁴ image tiles of 16 × 16, far
  // below the 2³² that 32 bits count.
  return base::quantity::ImageTileCount(static_cast<std::uint32_t>(
      static_cast<std::int64_t>(columns) * static_cast<std::int64_t>(rows)));
}

std::vector<Zone> ZonesOf(Zone image, base::quantity::ImageTileCount size) {
  UMBRA_EXPECTS(size > base::quantity::ImageTileCount(),
                "a zone holds at least one image tile");
  std::vector<Zone> zones;
  for (base::quantity::ImageTileIndex first = image.first; first < image.end;
       first += size) {
    zones.push_back({
        .first = first,
        .end = std::min(first + size, image.end),
    });
  }
  return zones;
}

Zone WholeImageOf(const PixelWindow& window) {
  return {
      .first = base::quantity::ImageTileIndex(0),
      .end = base::quantity::ImageTileIndex(0) + ImageTilesIn(window),
  };
}

}  // namespace umbra::contract::product
