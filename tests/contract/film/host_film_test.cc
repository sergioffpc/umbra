// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a host film gives its memory to a film of the next frame
// (include/umbra/contract/film/host_film.h). The memory still holds the old
// frame's numbers, and none of them may reach the new image. The tests check
// these properties:
//
// 1. A film that takes the memory holds no pass before its first hand-over,
//    whether or not the old frame sent its passes.
// 2. After one hand-over, it holds the passes and means of that hand-over
//    alone.
// 3. A film that a device has already handed over to keeps its own memory.

#include "umbra/contract/film/host_film.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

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

// The passes [first, end).
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::PassIndex(first),
          .end = base::quantity::PassIndex(end)};
}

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

// A device film of `samples` samples in each pixel, whose means are all
// `mean`.
std::vector<float> FilmOf(float samples, float mean) {
  std::vector<float> film(kFloats, mean);
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    film.at(pixel) = samples;
  }
  return film;
}

// Hands `film`, which averages `ranges`, over to `host`.
void HandOver(HostFilm& host, const PassRanges& ranges,
              const std::vector<float>& film) {
  const auto added = host.Add(
      TwoPixels(), ZonePasses(kZone, ranges),
      [&film](std::span<float> into) -> std::expected<void, base::core::Error> {
        std::ranges::copy(film, into.begin());
        return {};
      });
  ASSERT_TRUE(added.has_value()) << added.error().message();
}

// What `host` holds: its passes, and its floats.
struct Held {
  // The passes `host` holds, empty when it holds none.
  PassRanges ranges;
  // The film's means, count plane first, as FilmView::means lays them out.
  std::vector<float> floats;
};

// Returns what `host` holds, copied under its lock.
Held HeldBy(const HostFilm& host) {
  Held held;
  host.Read([&held](const FilmView& view) {
    if (view.ranges != nullptr) {
      held.ranges = view.ranges->In(kZone);
    }
    held.floats.assign(view.means.begin(), view.means.end());
  });
  return held;
}

// A film that takes the memory of a frame whose last partial film was sent
// holds no pass. After one hand-over, it holds that hand-over alone.
TEST(HostFilmTest, AFilmOfTheNextFrameHoldsOnlyItsOwnPasses) {
  HostFilm before;
  HandOver(before, PassRanges{Passes(0, 4)}, FilmOf(4.0F, 0.25F));
  HandOver(before, PassRanges{Passes(4, 6)}, FilmOf(2.0F, 0.75F));
  before.Take([](const FilmView&) {});

  HostFilm next;
  next.Reuse(before.Release());
  EXPECT_EQ(HeldBy(next).ranges.passes(), base::quantity::PassCount());

  HandOver(next, PassRanges{Passes(0, 3)}, FilmOf(3.0F, 0.5F));
  const Held held = HeldBy(next);
  EXPECT_EQ(held.ranges, PassRanges{Passes(0, 3)});
  EXPECT_EQ(held.floats, FilmOf(3.0F, 0.5F));
}

// A film released with passes it still holds passes none of them on.
TEST(HostFilmTest, AFilmReleasedWithItsPassesHandsOnNoPass) {
  HostFilm before;
  HandOver(before, PassRanges{Passes(0, 4)}, FilmOf(4.0F, 0.25F));

  HostFilm next;
  next.Reuse(before.Release());
  EXPECT_EQ(HeldBy(before).ranges.passes(), base::quantity::PassCount());
  EXPECT_EQ(HeldBy(next).ranges.passes(), base::quantity::PassCount());

  HandOver(next, PassRanges{Passes(0, 1)}, FilmOf(1.0F, 0.125F));
  HandOver(next, PassRanges{Passes(1, 2)}, FilmOf(1.0F, 0.375F));
  const Held held = HeldBy(next);
  EXPECT_EQ(held.ranges, PassRanges{Passes(0, 2)});
  EXPECT_EQ(held.floats, FilmOf(2.0F, 0.25F));
}

// A film that a device handed over to keeps what it holds when it is
// offered the memory of another.
TEST(HostFilmTest, AFilmHandedOverToKeepsItsOwn) {
  HostFilm before;
  HandOver(before, PassRanges{Passes(0, 4)}, FilmOf(4.0F, 0.25F));

  HostFilm next;
  HandOver(next, PassRanges{Passes(4, 5)}, FilmOf(1.0F, 0.5F));
  next.Reuse(before.Release());
  const Held held = HeldBy(next);
  EXPECT_EQ(held.ranges, PassRanges{Passes(4, 5)});
  EXPECT_EQ(held.floats, FilmOf(1.0F, 0.5F));
}

}  // namespace
}  // namespace umbra::contract::film
