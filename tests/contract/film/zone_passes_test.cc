// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the passes that a film holds in each zone
// (include/umbra/contract/film/zone_passes.h).
//
// The sets are small and written out by hand: a zone of image tiles, and the
// number of passes it holds. The expected sets, and the expected fewest passes
// of a zone, are counted by hand too.

#include "umbra/contract/film/zone_passes.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::film {
namespace {

using base::quantity::PassCount;

// The zone of image tiles [first, end).
product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// Passes added to one zone add to its count. Passes of another zone, apart
// from it, stay with that zone, and the zones are listed by their first image
// tile.
TEST(ZonePassesTest, KeepsThePassesOfEachZoneApart) {
  ZonePasses set;
  set.Add(ZoneOf(8, 16), PassCount(4));
  set.Add(ZoneOf(0, 8), PassCount(2));
  set.Add(ZoneOf(8, 16), PassCount(2));

  ASSERT_EQ(set.zones().size(), 2U);
  EXPECT_EQ(set.zones()[0].zone, ZoneOf(0, 8));
  EXPECT_EQ(set.zones()[0].passes, PassCount(2));
  EXPECT_EQ(set.zones()[1].zone, ZoneOf(8, 16));
  EXPECT_EQ(set.zones()[1].passes, PassCount(6));
  EXPECT_EQ(set.In(ZoneOf(8, 16)), PassCount(6));
  EXPECT_EQ(set.In(ZoneOf(16, 24)), PassCount(0));
  EXPECT_FALSE(set.IsEmpty());
  EXPECT_TRUE(ZonePasses().IsEmpty());
}

// A zone with no pass is not kept, so a set made of one is empty, and equals
// the empty set.
TEST(ZonePassesTest, KeepsNoZoneWithoutPasses) {
  const ZonePasses set(ZoneOf(0, 8), PassCount(0));
  EXPECT_TRUE(set.IsEmpty());
  EXPECT_EQ(set, ZonePasses());
}

// Passes added to a part of a zone split it: the part holds the passes of
// both, and the rest of the zone keeps its own. Neighbours that come to hold
// as many passes join into one zone.
TEST(ZonePassesTest, SplitsAZoneThatTakesPassesInAPart) {
  ZonePasses set(ZoneOf(8, 16), PassCount(4));
  set.Add(ZoneOf(4, 12), PassCount(4));

  ASSERT_EQ(set.zones().size(), 3U);
  EXPECT_EQ(set.zones()[0].zone, ZoneOf(4, 8));
  EXPECT_EQ(set.zones()[0].passes, PassCount(4));
  EXPECT_EQ(set.zones()[1].zone, ZoneOf(8, 12));
  EXPECT_EQ(set.zones()[1].passes, PassCount(8));
  EXPECT_EQ(set.zones()[2].zone, ZoneOf(12, 16));
  EXPECT_EQ(set.zones()[2].passes, PassCount(4));

  set.Add(ZoneOf(12, 16), PassCount(4));
  set.Add(ZoneOf(4, 8), PassCount(4));
  EXPECT_EQ(set, ZonePasses(ZoneOf(4, 16), PassCount(8)));
}

// The passes of a zone are the fewest that an image tile of it holds, and
// none once one of its image tiles is in no zone of the set.
TEST(ZonePassesTest, GivesTheFewestPassesOfAnImageTileOfAZone) {
  ZonePasses set(ZoneOf(0, 8), PassCount(8));
  set.Add(ZoneOf(8, 16), PassCount(4));
  EXPECT_EQ(set.In(ZoneOf(4, 12)), PassCount(4));
  EXPECT_EQ(set.In(ZoneOf(0, 4)), PassCount(8));
  EXPECT_EQ(set.In(ZoneOf(12, 20)), PassCount(0));
  EXPECT_EQ(set.In(ZoneOf(0, 16)), PassCount(4));
  EXPECT_EQ(ZonePasses().In(ZoneOf(0, 16)), PassCount(0));

  set.Add(ZoneOf(20, 24), PassCount(4));
  EXPECT_EQ(set.In(ZoneOf(0, 24)), PassCount(0));
}

// Without takes out the passes of each image tile that `removed` holds there.
// A zone left with no pass goes, and the other zones stay whole.
TEST(ZonePassesTest, TakesOutThePassesOfEachZone) {
  ZonePasses from(ZoneOf(0, 8), PassCount(8));
  from.Add(ZoneOf(8, 16), PassCount(4));
  from.Add(ZoneOf(16, 24), PassCount(4));
  ZonePasses removed(ZoneOf(0, 8), PassCount(2));
  removed.Add(ZoneOf(8, 16), PassCount(4));

  ZonePasses expected(ZoneOf(0, 8), PassCount(6));
  expected.Add(ZoneOf(16, 24), PassCount(4));
  EXPECT_EQ(Without(from, removed), expected);
}

// Without takes out passes of a part of a zone, and of a zone that spans
// several, image tile by image tile. Where `removed` holds more, none are
// left.
TEST(ZonePassesTest, TakesOutThePassesOfZonesCutOtherwise) {
  const ZonePasses from(ZoneOf(0, 16), PassCount(64));
  ZonePasses removed(ZoneOf(0, 3), PassCount(64));
  removed.Add(ZoneOf(3, 4), PassCount(16));
  removed.Add(ZoneOf(16, 20), PassCount(4));

  ZonePasses expected(ZoneOf(3, 4), PassCount(48));
  expected.Add(ZoneOf(4, 16), PassCount(64));
  EXPECT_EQ(Without(from, removed), expected);
  EXPECT_EQ(Without(ZonePasses(ZoneOf(0, 4), PassCount(2)),
                    ZonePasses(ZoneOf(0, 4), PassCount(8))),
            ZonePasses());
}

// OutsideOf keeps the image tiles of a set where the other holds no pass,
// with their own passes.
TEST(ZonePassesTest, KeepsTheImageTilesWhereTheOtherHoldsNoPass) {
  const ZonePasses set(ZoneOf(0, 16), PassCount(8));
  ZonePasses other(ZoneOf(4, 8), PassCount(1));
  other.Add(ZoneOf(12, 20), PassCount(64));

  ZonePasses expected(ZoneOf(0, 4), PassCount(8));
  expected.Add(ZoneOf(8, 12), PassCount(8));
  EXPECT_EQ(OutsideOf(set, other), expected);
  EXPECT_EQ(OutsideOf(set, ZonePasses()), set);
}

// A set contains another when each image tile holds at least as many passes
// as the other gives it, whatever zones the two cut.
TEST(ZonePassesTest, ContainsThePassesOfItsZones) {
  ZonePasses whole(ZoneOf(0, 8), PassCount(8));
  whole.Add(ZoneOf(8, 16), PassCount(2));
  EXPECT_TRUE(Contains(whole, ZonePasses(ZoneOf(0, 8), PassCount(8))));
  EXPECT_TRUE(Contains(whole, ZonePasses()));
  EXPECT_FALSE(Contains(whole, ZonePasses(ZoneOf(8, 16), PassCount(3))));
  EXPECT_TRUE(Contains(whole, ZonePasses(ZoneOf(0, 4), PassCount(1))));
  EXPECT_FALSE(Contains(whole, ZonePasses(ZoneOf(4, 20), PassCount(1))));
  EXPECT_TRUE(Contains(whole, ZonePasses(ZoneOf(4, 16), PassCount(2))));
}

// The image tile passes of a set: each zone's passes, as many times as it has
// image tiles.
TEST(ZonePassesTest, CountsThePassesOfEachImageTile) {
  ZonePasses set(ZoneOf(0, 8), PassCount(8));
  set.Add(ZoneOf(8, 10), PassCount(4));
  EXPECT_EQ(ImageTilePasses(set), base::quantity::ImageTilePassTotal(72));
  EXPECT_EQ(ImageTilePasses(ZonePasses()),
            base::quantity::ImageTilePassTotal(0));
}

// The sum of two sets holds the passes of both in each image tile, as Add
// gives them, whatever zones the two cut.
TEST(ZonePassesTest, SumsThePassesOfTwoSets) {
  const ZonePasses one(ZoneOf(0, 8), PassCount(8));
  const ZonePasses other(ZoneOf(4, 12), PassCount(2));
  ZonePasses expected(ZoneOf(0, 4), PassCount(8));
  expected.Add(ZoneOf(4, 8), PassCount(10));
  expected.Add(ZoneOf(8, 12), PassCount(2));
  EXPECT_EQ(Sum(one, other), expected);
  EXPECT_EQ(Sum(one, ZonePasses()), one);
  EXPECT_EQ(Sum(ZonePasses(), ZonePasses()), ZonePasses());
}

// The count of the passes of one image tile (base::quantity::PassCount) has
// 32 bits, and holds at most 4294967295. Two sets whose
// passes of an image tile are more than that have no sum: 4294967295 and 1
// make 4294967296, which a count that wraps would hold as 0. Two sets whose
// largest counts lie in different image tiles add, since no image tile holds
// both.
TEST(ZonePassesTest, GivesNoSumThatACountDoesNotHold) {
  const PassCount most(std::numeric_limits<std::uint32_t>::max());
  const ZonePasses large(ZoneOf(0, 8), most);
  EXPECT_EQ(Sum(large, ZonePasses(ZoneOf(4, 12), PassCount(1))), std::nullopt);
  EXPECT_EQ(Sum(ZonePasses(ZoneOf(7, 8), PassCount(2)), large), std::nullopt);
  EXPECT_EQ(Sum(large, large), std::nullopt);

  ZonePasses apart(ZoneOf(0, 8), most);
  apart.Add(ZoneOf(8, 16), most);
  EXPECT_EQ(Sum(large, ZonePasses(ZoneOf(8, 16), most)), apart);
  // The most that a count holds is a sum like any other.
  EXPECT_EQ(Sum(ZonePasses(ZoneOf(0, 8), PassCount(most.Value() - 1)),
                ZonePasses(ZoneOf(0, 8), PassCount(1))),
            large);
}

}  // namespace
}  // namespace umbra::contract::film
