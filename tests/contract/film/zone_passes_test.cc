// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the passes that a film holds in each zone
// (include/umbra/contract/film/zone_passes.h).
//
// The sets are small and written out by hand: a zone of image tiles, and the
// ranges of passes it holds. The expected sets, and the expected smallest
// number of passes of an image, are counted by hand too.

#include "umbra/contract/film/zone_passes.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using base::quantity::PassCount;
using base::quantity::PassIndex;

// The zone of image tiles [first, end).
product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The passes [first, end).
PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// Passes added to one zone merge into its ranges. Passes of another zone, apart
// from it, stay with that zone, and the zones are listed by their first image
// tile.
TEST(ZonePassesTest, KeepsThePassesOfEachZoneApart) {
  ZonePasses set;
  set.Add(ZoneOf(8, 16), PassRanges{Passes(0, 4)});
  set.Add(ZoneOf(0, 8), PassRanges{Passes(0, 2)});
  set.Add(ZoneOf(8, 16), PassRanges{Passes(4, 6)});

  ASSERT_EQ(set.zones().size(), 2U);
  EXPECT_EQ(set.zones()[0].zone, ZoneOf(0, 8));
  EXPECT_EQ(set.zones()[0].ranges, PassRanges{Passes(0, 2)});
  EXPECT_EQ(set.zones()[1].zone, ZoneOf(8, 16));
  EXPECT_EQ(set.zones()[1].ranges, PassRanges{Passes(0, 6)});
  EXPECT_EQ(set.In(ZoneOf(8, 16)), PassRanges{Passes(0, 6)});
  EXPECT_EQ(set.In(ZoneOf(16, 24)), PassRanges{});
  EXPECT_FALSE(set.IsEmpty());
  EXPECT_TRUE(ZonePasses().IsEmpty());
}

// A zone with no pass is not kept, so a set made of one is empty, and equals
// the empty set.
TEST(ZonePassesTest, KeepsNoZoneWithoutPasses) {
  const ZonePasses set(ZoneOf(0, 8), PassRanges{});
  EXPECT_TRUE(set.IsEmpty());
  EXPECT_EQ(set, ZonePasses());
}

// Passes added to a part of a zone split it: the part holds the passes of
// both, and the rest of the zone keeps its own. Neighbours that come to hold
// the same passes join into one zone.
TEST(ZonePassesTest, SplitsAZoneThatTakesPassesInAPart) {
  ZonePasses set(ZoneOf(8, 16), PassRanges{Passes(0, 4)});
  set.Add(ZoneOf(4, 12), PassRanges{Passes(4, 8)});

  ASSERT_EQ(set.zones().size(), 3U);
  EXPECT_EQ(set.zones()[0].zone, ZoneOf(4, 8));
  EXPECT_EQ(set.zones()[0].ranges, PassRanges{Passes(4, 8)});
  EXPECT_EQ(set.zones()[1].zone, ZoneOf(8, 12));
  EXPECT_EQ(set.zones()[1].ranges, PassRanges{Passes(0, 8)});
  EXPECT_EQ(set.zones()[2].zone, ZoneOf(12, 16));
  EXPECT_EQ(set.zones()[2].ranges, PassRanges{Passes(0, 4)});

  set.Add(ZoneOf(12, 16), PassRanges{Passes(4, 8)});
  set.Add(ZoneOf(4, 8), PassRanges{Passes(0, 4)});
  EXPECT_EQ(set, ZonePasses(ZoneOf(4, 16), PassRanges{Passes(0, 8)}));
}

// The passes of a zone are those that every image tile of it holds, and none
// once one of its image tiles is in no zone of the set.
TEST(ZonePassesTest, GivesThePassesThatEveryImageTileOfAZoneHolds) {
  ZonePasses set(ZoneOf(0, 8), PassRanges{Passes(0, 8)});
  set.Add(ZoneOf(8, 16), PassRanges{Passes(0, 4)});
  EXPECT_EQ(set.In(ZoneOf(4, 12)), PassRanges{Passes(0, 4)});
  EXPECT_EQ(set.In(ZoneOf(0, 4)), PassRanges{Passes(0, 8)});
  EXPECT_EQ(set.In(ZoneOf(12, 20)), PassRanges{});
}

// Without takes out the passes of each zone that `removed` holds in the same
// zone. A zone left with no pass goes, and the other zones stay whole.
TEST(ZonePassesTest, TakesOutThePassesOfEachZone) {
  ZonePasses from(ZoneOf(0, 8), PassRanges{Passes(0, 8)});
  from.Add(ZoneOf(8, 16), PassRanges{Passes(0, 4)});
  from.Add(ZoneOf(16, 24), PassRanges{Passes(0, 4)});
  ZonePasses removed(ZoneOf(0, 8), PassRanges{Passes(2, 4)});
  removed.Add(ZoneOf(8, 16), PassRanges{Passes(0, 4)});

  ZonePasses expected(ZoneOf(0, 8), PassRanges{Passes(0, 2), Passes(4, 8)});
  expected.Add(ZoneOf(16, 24), PassRanges{Passes(0, 4)});
  EXPECT_EQ(Without(from, removed), expected);
}

// Without takes out passes of a part of a zone, and of a zone that spans
// several, image tile by image tile.
TEST(ZonePassesTest, TakesOutThePassesOfZonesCutOtherwise) {
  ZonePasses from(ZoneOf(0, 16), PassRanges{Passes(0, 64)});
  ZonePasses removed(ZoneOf(0, 3), PassRanges{Passes(0, 64)});
  removed.Add(ZoneOf(3, 4), PassRanges{Passes(0, 16)});

  ZonePasses expected(ZoneOf(3, 4), PassRanges{Passes(16, 64)});
  expected.Add(ZoneOf(4, 16), PassRanges{Passes(0, 64)});
  EXPECT_EQ(Without(from, removed), expected);
  EXPECT_TRUE(Contains(from, removed));
  EXPECT_FALSE(Contains(removed, from));
}

// Two films may be joined when no pixel would hold a pass twice: where their
// zones share image tiles, they share no pass. Zones apart may hold the same
// passes.
TEST(ZonePassesTest, JoinsFilmsThatShareNoPassOfAPixel) {
  const ZonePasses left(ZoneOf(0, 8), PassRanges{Passes(0, 4)});
  EXPECT_TRUE(
      CanJoin(left, ZonePasses(ZoneOf(8, 16), PassRanges{Passes(0, 4)})));
  EXPECT_TRUE(
      CanJoin(left, ZonePasses(ZoneOf(0, 8), PassRanges{Passes(4, 8)})));
  EXPECT_FALSE(
      CanJoin(left, ZonePasses(ZoneOf(0, 8), PassRanges{Passes(3, 8)})));
  EXPECT_FALSE(
      CanJoin(left, ZonePasses(ZoneOf(4, 12), PassRanges{Passes(2, 3)})));
  EXPECT_TRUE(
      CanJoin(left, ZonePasses(ZoneOf(4, 12), PassRanges{Passes(4, 5)})));
}

// A set contains another when each image tile holds every pass that the other
// gives it, whatever zones the two cut.
TEST(ZonePassesTest, ContainsThePassesOfItsZones) {
  ZonePasses whole(ZoneOf(0, 8), PassRanges{Passes(0, 8)});
  whole.Add(ZoneOf(8, 16), PassRanges{Passes(0, 2)});
  EXPECT_TRUE(
      Contains(whole, ZonePasses(ZoneOf(0, 8), PassRanges{Passes(2, 4)})));
  EXPECT_TRUE(Contains(whole, ZonePasses()));
  EXPECT_FALSE(
      Contains(whole, ZonePasses(ZoneOf(8, 16), PassRanges{Passes(1, 3)})));
  EXPECT_TRUE(
      Contains(whole, ZonePasses(ZoneOf(0, 4), PassRanges{Passes(0, 1)})));
  EXPECT_FALSE(
      Contains(whole, ZonePasses(ZoneOf(4, 12), PassRanges{Passes(0, 4)})));
}

// The smallest number of passes that an image tile of the image holds: 0 while
// one of them is in no zone, and else that of the zone with the fewest.
TEST(ZonePassesTest, CountsTheFewestPassesOfAnImageTile) {
  const product::Zone image = ZoneOf(0, 24);
  ZonePasses set(ZoneOf(0, 8), PassRanges{Passes(0, 8)});
  set.Add(ZoneOf(16, 24), PassRanges{Passes(0, 4)});
  EXPECT_EQ(LeastPasses(set, image), PassCount(0));

  set.Add(ZoneOf(8, 16), PassRanges{Passes(0, 2), Passes(4, 6)});
  EXPECT_EQ(LeastPasses(set, image), PassCount(4));
  EXPECT_EQ(LeastPasses(ZonePasses(), image), PassCount(0));
  EXPECT_EQ(LeastPasses(ZonePasses(image, PassRanges{Passes(0, 64)}), image),
            PassCount(64));
}

// The image tile passes of a set: each zone's passes, as many times as it has
// image tiles.
TEST(ZonePassesTest, CountsThePassesOfEachImageTile) {
  ZonePasses set(ZoneOf(0, 8), PassRanges{Passes(0, 8)});
  set.Add(ZoneOf(8, 10), PassRanges{Passes(0, 2), Passes(4, 6)});
  EXPECT_EQ(ImageTilePasses(set), base::quantity::ImageTilePassTotal(72));
  EXPECT_EQ(ImageTilePasses(ZonePasses()),
            base::quantity::ImageTilePassTotal(0));
}

}  // namespace
}  // namespace umbra::contract::film
