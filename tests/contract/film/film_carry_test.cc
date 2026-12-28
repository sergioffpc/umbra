// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a render node gives the memory of a finished frame's films to the
// next frame of the same product (include/umbra/contract/film/film_carry.h).
// The tests check these properties:
//
// 1. The memory reaches the next frame's films. That frame may begin while the
//    one before still renders, or after it has ended.
// 2. The films that take the memory hold no pass.
// 3. The memory of a product that the next frame does not have is freed. The
//    product may end before or after the next frame is known.
//
// A test sees that a film holds memory by its view: the means are as long as
// the layout's floats, with no pass. A film without memory has no means.

#include "umbra/contract/film/film_carry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using ::umbra::base::quantity::ProductCount;
using ::umbra::base::quantity::ProductIndex;

// The zone of the films' passes: one image tile, so that a pass of it is one
// pass of an image tile.
constexpr product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// The pixels of the films, and the channels of their one var.
constexpr std::size_t kPixels = 2;
constexpr std::uint32_t kChannels = 3;
// The floats of a film: the count plane's floats, then the var plane's.
constexpr std::size_t kFloats = kPixels + (kPixels * kChannels);
// The devices of the render node: one host film each.
constexpr std::size_t kDevices = 2;

// Returns the layout of a film of kPixels pixels, whose one var has
// kChannels channels. The count plane comes first, then the var's plane.
FilmLayout TwoPixels() {
  FilmLayout layout;
  layout.storage.at(0) = {.offset = FilmFloatIndex(kPixels),
                          .channels = base::quantity::ChannelCount(kChannels)};
  layout.count = PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = FilmFloatCount(kFloats);
  return layout;
}

// Hands a film of one pass over to each of `films`.
void HandOverEach(std::span<HostFilm> films) {
  for (HostFilm& film : films) {
    const auto added = film.Add(
        TwoPixels(),
        ZonePasses(kZone, PassRanges{{.first = base::quantity::PassIndex(0),
                                      .end = base::quantity::PassIndex(1)}}),
        [](std::span<float> into) -> std::expected<void, base::core::Error> {
          std::ranges::fill(into, 1.0F);
          return {};
        });
    ASSERT_TRUE(added.has_value()) << added.error().message();
  }
}

// Whether each of `films` holds the memory of a film of the layout, and no
// pass.
bool EachHoldsMemoryAndNoPass(std::span<const HostFilm> films) {
  return std::ranges::all_of(films, [](const HostFilm& film) {
    bool held = false;
    film.Read([&held](const FilmView& view) {
      held = view.means.size() == kFloats &&
             view.passes == base::quantity::ImageTilePassTotal();
    });
    return held;
  });
}

// Whether each of `films` holds no memory.
bool EachHoldsNoMemory(std::span<const HostFilm> films) {
  return std::ranges::all_of(films, [](const HostFilm& film) {
    bool empty = false;
    film.Read([&empty](const FilmView& view) { empty = view.means.empty(); });
    return empty;
  });
}

// The next frame of the product begins while its frame before renders, as
// when a render node syncs one ahead. The frame before's films give it their
// memory as that frame ends.
TEST(FilmCarryTest, AFrameBegunAheadTakesTheMemoryAsTheFrameBeforeEnds) {
  FilmCarry carry;
  std::array<HostFilm, kDevices> before;
  std::array<HostFilm, kDevices> next;
  carry.Begin(ProductIndex(0), before);
  HandOverEach(before);
  carry.Begin(ProductIndex(0), next);
  EXPECT_TRUE(EachHoldsNoMemory(next));

  carry.End(ProductIndex(0), before);
  EXPECT_TRUE(EachHoldsNoMemory(before));
  EXPECT_TRUE(EachHoldsMemoryAndNoPass(next));
}

// The next frame of the product begins once its frame before has ended. It
// takes the memory the frame before left.
TEST(FilmCarryTest, AFrameBegunLaterTakesTheMemoryLeft) {
  FilmCarry carry;
  std::array<HostFilm, kDevices> before;
  std::array<HostFilm, kDevices> next;
  carry.Begin(ProductIndex(0), before);
  HandOverEach(before);
  carry.End(ProductIndex(0), before);

  carry.Begin(ProductIndex(0), next);
  EXPECT_TRUE(EachHoldsMemoryAndNoPass(next));
}

// A frame of one product follows a frame of two. The second product's memory
// is freed when its product frame ends before the next frame is known.
TEST(FilmCarryTest, AProductTheNextFrameLacksFreesTheMemoryLeft) {
  FilmCarry carry;
  std::array<HostFilm, kDevices> before;
  carry.Begin(ProductIndex(1), before);
  HandOverEach(before);
  carry.End(ProductIndex(1), before);
  carry.Keep(ProductCount(1));

  std::array<HostFilm, kDevices> later;
  carry.Begin(ProductIndex(1), later);
  EXPECT_TRUE(EachHoldsNoMemory(later));
}

// A frame of one product follows a frame of two. The second product's memory
// is freed when its product frame ends once the next frame is known.
TEST(FilmCarryTest, AProductTheNextFrameLacksFreesItsMemoryAsItEnds) {
  FilmCarry carry;
  std::array<HostFilm, kDevices> before;
  carry.Begin(ProductIndex(1), before);
  HandOverEach(before);
  carry.Keep(ProductCount(1));
  carry.End(ProductIndex(1), before);
  EXPECT_TRUE(EachHoldsNoMemory(before));

  std::array<HostFilm, kDevices> later;
  carry.Begin(ProductIndex(1), later);
  EXPECT_TRUE(EachHoldsNoMemory(later));
}

}  // namespace
}  // namespace umbra::contract::film
