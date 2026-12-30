// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the coordinator node's ledger of the passes of one product frame
// (src/coordinator/run/pass_ledger.h). The tests check five
// properties:
//
// 1. The ledger cuts zones, in order, from the image tiles it has not handed
//    out, each with every pass left of its image tiles.
// 2. A render node holds the passes of its zones until a partial film of
//    them folds. The ledger says whether it holds as many passes as a film
//    names.
// 3. A render node that is lost or gone returns exactly the passes it
//    holds. So does a render node whose device lost some of them, and those
//    wait until no render node holds a pass of their image tiles. The next
//    zones take those image tiles before any new one.
// 4. A product frame resumed from a checkpoint hands out only the passes it
//    lacks.
// 5. Whatever is lost and handed out again, every pass of every image tile
//    folds once, in order.
//
// The tests hand out the zones of one image of 8 image tiles, kImage.
// The types check a sixth property, as the file compiles. TakeZone accepts a
// render node, then work in passes of image tiles, and nothing else.

#include "pass_ledger.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/zone_feed.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::identity::RenderNodeId;
using ::umbra::base::quantity::ImageTilePassTotal;
using ::umbra::base::quantity::PassCount;
using ::umbra::base::quantity::SampleCount;
using ::umbra::contract::film::ZonePasses;
using ::umbra::contract::pass::TakenZone;
using ::umbra::contract::product::Zone;

// The zone of image tiles [first, end).
constexpr Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The image of the tests: 8 image tiles, the one zone of a ledger.
constexpr Zone kImage = ZoneOf(0, 8);
constexpr std::array kWholeImage{kImage};

// `passes` passes of each image tile of `zone`.
ZonePasses Held(Zone zone, std::uint32_t passes) {
  return ZonePasses(zone, PassCount(passes));
}

// A zone is taken for a render node, then work in passes of image tiles.
static_assert(std::is_invocable_v<decltype(&PassLedger::TakeZone), PassLedger&,
                                  RenderNodeId, ImageTilePassTotal>);
// The two do not swap.
static_assert(!std::is_invocable_v<decltype(&PassLedger::TakeZone), PassLedger&,
                                   ImageTilePassTotal, RenderNodeId>);
// A raw number is neither a render node nor work.
static_assert(!std::is_invocable_v<decltype(&PassLedger::TakeZone), PassLedger&,
                                   std::uint32_t, std::uint64_t>);
static_assert(!std::is_invocable_v<decltype(&PassLedger::TakeZone), PassLedger&,
                                   RenderNodeId, std::uint64_t>);
// A ledger is made of a count of samples and zones, not of passes or of a
// number.
static_assert(
    std::is_constructible_v<PassLedger, SampleCount, std::span<const Zone>>);
static_assert(
    !std::is_constructible_v<PassLedger, PassCount, std::span<const Zone>>);
static_assert(
    !std::is_constructible_v<PassLedger, std::uint32_t, std::span<const Zone>>);

// A zone's passes, as a half-open range: its first pass, and the pass after
// its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// Returns the range of passes of `taken` as a pair, for comparison.
Passes RangeOf(const TakenZone& taken) {
  return {taken.passes.first.Value(), taken.passes.end.Value()};
}

// The render node of id `id`.
RenderNodeId RenderNode(std::uint32_t id) { return RenderNodeId{id}; }

// Work of `passes` passes of image tiles.
ImageTilePassTotal Work(std::uint64_t passes) {
  return ImageTilePassTotal(passes);
}

// The passes that have folded into each image tile of 8, as the films of a test
// fold them, by the image tile's number.
class FoldedTiles {
 public:
  // Folds `passes` passes from the pass `first` on into each image tile of
  // `zone`. Fails the test when an image tile holds other passes than the
  // ones before `first`: a pass would then fold twice, or out of order.
  void Fold(Zone zone, std::uint32_t first, std::uint32_t passes) {
    for (auto tile = zone.first; tile < zone.end; ++tile) {
      std::uint32_t& folded = tiles_.at(tile.Position());
      EXPECT_EQ(folded, first)
          << "image tile " << tile.Value() << " holds passes out of order";
      folded += passes;
    }
  }
  // Whether every image tile holds `passes` passes.
  [[nodiscard]] bool HasEveryPass(std::uint32_t passes) const {
    for (const std::uint32_t folded : tiles_) {
      if (folded != passes) {
        return false;
      }
    }
    return true;
  }

 private:
  std::array<std::uint32_t, 8> tiles_{};
};

// The ledger cuts zones in order from the image tiles it has not handed out,
// each with all their passes. Of 4 passes, work of 12 covers 3 image tiles.
// The next zone takes the 5 image tiles left, and the one after is empty.
TEST(PassLedgerTest, CutsZonesInOrderUntilNoPassIsLeft) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  const TakenZone first = ledger.TakeZone(RenderNode(1), Work(12));
  EXPECT_EQ(first.zone, ZoneOf(0, 3));
  EXPECT_EQ(RangeOf(first), (Passes{0, 4}));
  const TakenZone second = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(second.zone, ZoneOf(3, 8));
  EXPECT_EQ(RangeOf(second), (Passes{0, 4}));
  EXPECT_TRUE(ledger.TakeZone(RenderNode(1), Work(1)).IsEmpty());
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
}

// A render node holds the passes of its zones that no partial film has folded.
// Render node 1 takes image tiles 0 to 3, and its film folds all 4 passes of
// image tiles 0 and 1, and the first of 2 and 3. When the render node goes, the
// other 3 passes of image tiles 2 and 3 return.
TEST(PassLedgerTest, ARenderNodeHoldsWhatNoFilmOfItHasFolded) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  EXPECT_EQ(ledger.TakeZone(RenderNode(1), Work(16)).zone, ZoneOf(0, 4));
  EXPECT_EQ(ledger.TakeZone(RenderNode(2), Work(16)).zone, ZoneOf(4, 8));
  ZonePasses folded = Held(ZoneOf(0, 2), 4);
  folded.Add(Held(ZoneOf(2, 4), 1));
  ledger.Folded(RenderNode(1), folded);
  EXPECT_EQ(ledger.Return(RenderNode(1)), Held(ZoneOf(2, 4), 3));
  EXPECT_EQ(ledger.Return(RenderNode(2)), Held(ZoneOf(4, 8), 4));
  EXPECT_EQ(ledger.Return(RenderNode(3)), ZonePasses());
}

// A render node holds the passes of a film when it holds as many in each
// image tile. Render node 1 takes image tiles 0 to 3, and render node 2 takes
// 4 to 7. Render node 1 does not hold image tiles 3 and 4 together, since 4 is
// render node 2's, nor a fifth pass. Once 2 passes of its image tiles fold, it
// holds only the 2 after them.
TEST(PassLedgerTest, ARenderNodeHoldsAFilmWhenItHoldsAsManyPasses) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  static_cast<void>(ledger.TakeZone(RenderNode(1), Work(16)));
  static_cast<void>(ledger.TakeZone(RenderNode(2), Work(16)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), ZonePasses()));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(0, 4), 4)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(1, 3), 2)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(2), Held(ZoneOf(4, 8), 4)));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(3, 5), 1)));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(0, 1), 5)));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(3), Held(ZoneOf(0, 1), 1)));
  ledger.Folded(RenderNode(1), Held(ZoneOf(0, 4), 2));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(0, 4), 4)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), Held(ZoneOf(0, 4), 2)));
}

// A render node that is gone returns the passes it held, and they count as left
// to hand out. Render node 1 takes image tiles 0 to 3, and the first pass of
// each folds. The other 3 of each return.
TEST(PassLedgerTest, ARenderNodeGoneReturnsWhatItHeld) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  static_cast<void>(ledger.TakeZone(RenderNode(1), Work(16)));
  static_cast<void>(ledger.TakeZone(RenderNode(2), Work(16)));
  ledger.Folded(RenderNode(1), Held(ZoneOf(0, 4), 1));
  EXPECT_EQ(ledger.Return(RenderNode(1)), Held(ZoneOf(0, 4), 3));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(12));
  // A render node that goes twice returns nothing the second time.
  EXPECT_EQ(ledger.Return(RenderNode(1)), ZonePasses());
}

// The next zones take returned image tiles before any not handed out. Render
// node 1 takes image tiles 0 and 1, render node 2 takes 2 and 3, and render
// node 1 is lost. Render node 2 then gets image tiles 0 and 1 again, and the
// zone ends before image tile 2, which it holds already.
TEST(PassLedgerTest, ReturnedImageTilesGoBeforeNewOnes) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  static_cast<void>(ledger.TakeZone(RenderNode(1), Work(8)));
  static_cast<void>(ledger.TakeZone(RenderNode(2), Work(8)));
  EXPECT_EQ(ledger.Return(RenderNode(1)), Held(ZoneOf(0, 2), 4));
  const TakenZone again = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(again.zone, ZoneOf(0, 2));
  EXPECT_EQ(RangeOf(again), (Passes{0, 4}));
  EXPECT_EQ(ledger.TakeZone(RenderNode(2), Work(100)).zone, ZoneOf(4, 8));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
}

// A render node that lost some of its passes returns those alone, and keeps
// holding the rest. Render node 1 holds image tiles 0 to 3, whose first pass
// folds. Its device loses the passes left of image tiles 2 and 3, and they
// return. A loss of passes it does not hold returns nothing more. The next
// zone takes image tiles 2 and 3 from their second pass. Render node 1 still
// holds image tiles 0 and 1.
TEST(PassLedgerTest, ARenderNodeReturnsTheLostPassesItHolds) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  static_cast<void>(ledger.TakeZone(RenderNode(1), Work(16)));
  ledger.Folded(RenderNode(1), Held(ZoneOf(0, 4), 1));
  EXPECT_EQ(ledger.Return(RenderNode(1), Held(ZoneOf(2, 4), 3)),
            Held(ZoneOf(2, 4), 3));
  EXPECT_EQ(ledger.Return(RenderNode(1), Held(ZoneOf(2, 4), 3)), ZonePasses());
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(22));
  const TakenZone again = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(again.zone, ZoneOf(2, 4));
  EXPECT_EQ(RangeOf(again), (Passes{1, 4}));
  EXPECT_EQ(ledger.Return(RenderNode(1)), Held(ZoneOf(0, 2), 3));
}

// The passes that a device lost wait while their render node holds others of
// their image tiles, so that the passes of each pixel fold in order. Render
// node 1 takes image tiles 0 to 3, and its device loses the last 2 passes of
// image tiles 2 and 3. The next zone takes image tiles 4 to 7, and none is
// left until a film of the first 2 passes of image tiles 2 and 3 folds.
TEST(PassLedgerTest, LostPassesWaitForTheFilmOfThePassesBefore) {
  PassLedger ledger(SampleCount(4), kWholeImage);
  static_cast<void>(ledger.TakeZone(RenderNode(1), Work(16)));
  EXPECT_EQ(ledger.Return(RenderNode(1), Held(ZoneOf(2, 4), 2)),
            Held(ZoneOf(2, 4), 2));
  EXPECT_EQ(ledger.NextPasses(), PassCount(4));
  EXPECT_EQ(ledger.TakeZone(RenderNode(2), Work(100)).zone, ZoneOf(4, 8));
  EXPECT_EQ(ledger.NextPasses(), PassCount(0));
  EXPECT_TRUE(ledger.TakeZone(RenderNode(2), Work(100)).IsEmpty());
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(4));

  ledger.Folded(RenderNode(1), Held(ZoneOf(2, 4), 2));
  EXPECT_EQ(ledger.NextPasses(), PassCount(2));
  const TakenZone again = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(again.zone, ZoneOf(2, 4));
  EXPECT_EQ(RangeOf(again), (Passes{2, 4}));
}

// A product frame resumed from a checkpoint hands out only the passes it lacks.
// Of 5 passes, the checkpoint holds 3 in image tiles 0 to 3. The zones take
// their passes 3 and 4, then the other image tiles whole.
TEST(PassLedgerTest, AResumedProductFrameHandsOutOnlyThePassesItLacks) {
  PassLedger ledger(SampleCount(5), kWholeImage, Held(ZoneOf(0, 4), 3));
  const TakenZone first = ledger.TakeZone(RenderNode(1), Work(100));
  EXPECT_EQ(first.zone, ZoneOf(0, 4));
  EXPECT_EQ(RangeOf(first), (Passes{3, 5}));
  const TakenZone second = ledger.TakeZone(RenderNode(1), Work(100));
  EXPECT_EQ(second.zone, ZoneOf(4, 8));
  EXPECT_EQ(RangeOf(second), (Passes{0, 5}));
  EXPECT_TRUE(ledger.TakeZone(RenderNode(1), Work(100)).IsEmpty());
}

// Zones are handed out, folded in part, lost and handed out again. Render node
// 1 takes image tiles 0 to 4, folds 2 passes of the first 2, and is lost.
// Render node 2 takes what returns before the rest. In the end, every image
// tile holds each of the 6 passes once.
TEST(PassLedgerTest, FoldsEveryPassOfEveryImageTileOnceAcrossALoss) {
  PassLedger ledger(SampleCount(6), kWholeImage);
  FoldedTiles tiles;
  const auto take_and_fold = [&](RenderNodeId render_node,
                                 ImageTilePassTotal work) {
    const TakenZone taken = ledger.TakeZone(render_node, work);
    ledger.Folded(render_node, ZonePasses(taken.zone, taken.passes.size()));
    tiles.Fold(taken.zone, taken.passes.first.Value(),
               taken.passes.size().Value());
    return taken;
  };
  EXPECT_EQ(ledger.TakeZone(RenderNode(1), Work(30)).zone, ZoneOf(0, 5));
  ledger.Folded(RenderNode(1), Held(ZoneOf(0, 2), 2));
  tiles.Fold(ZoneOf(0, 2), 0, 2);
  EXPECT_EQ(take_and_fold(RenderNode(2), Work(6)).zone, ZoneOf(5, 6));

  ZonePasses returned = Held(ZoneOf(0, 2), 4);
  returned.Add(Held(ZoneOf(2, 5), 6));
  EXPECT_EQ(ledger.Return(RenderNode(1)), returned);
  const TakenZone again = take_and_fold(RenderNode(2), Work(100));
  EXPECT_EQ(again.zone, ZoneOf(0, 2));
  EXPECT_EQ(RangeOf(again), (Passes{2, 6}));
  while (!take_and_fold(RenderNode(2), Work(6)).IsEmpty()) {
  }
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
  EXPECT_EQ(ledger.Return(RenderNode(2)), ZonePasses());
  EXPECT_TRUE(tiles.HasEveryPass(6));
}

// A film may hold more passes in some image tiles of a zone than in others,
// as when a device hands over its film in the middle of a zone. What is left of
// the zone returns as it is, and goes out again in zones whose image tiles hold
// the same passes. Render node 1 takes image tiles 0 to 3 with their 8 passes.
// Its film folds all of them in image tile 0, and 4 in image tile 1, before it
// is lost.
TEST(PassLedgerTest, HandsOutAgainWhatAFilmLeftOfAZone) {
  PassLedger ledger(SampleCount(8), kWholeImage);
  EXPECT_EQ(ledger.TakeZone(RenderNode(1), Work(32)).zone, ZoneOf(0, 4));
  ZonePasses folded = Held(ZoneOf(0, 1), 8);
  folded.Add(Held(ZoneOf(1, 2), 4));
  ASSERT_TRUE(ledger.IsHolding(RenderNode(1), folded));
  ledger.Folded(RenderNode(1), folded);

  ZonePasses returned = Held(ZoneOf(1, 2), 4);
  returned.Add(Held(ZoneOf(2, 4), 8));
  EXPECT_EQ(ledger.Return(RenderNode(1)), returned);
  const TakenZone first = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(first.zone, ZoneOf(1, 2));
  EXPECT_EQ(RangeOf(first), (Passes{4, 8}));
  EXPECT_EQ(ledger.TakeZone(RenderNode(2), Work(16)).zone, ZoneOf(2, 4));
  const TakenZone last = ledger.TakeZone(RenderNode(2), Work(100));
  EXPECT_EQ(last.zone, ZoneOf(4, 8));
  EXPECT_EQ(RangeOf(last), (Passes{0, 8}));
}

// A zone handed out by its work holds as many image tiles as the work covers,
// each with every pass left of them, and at least one. The image is 8 image
// tiles of 4 passes. Work of 10 passes of image tiles covers 2 image tiles,
// and work of 1 still gives one. Image tiles 4 to 7 hold 2 passes already, so
// work of 4 covers 2 of them.
TEST(PassLedgerTest, CutsAZoneOfTheImageTilesThatItsWorkCovers) {
  PassLedger ledger(SampleCount(4), kWholeImage, Held(ZoneOf(4, 8), 2));
  const TakenZone first =
      ledger.TakeZone(RenderNode(1), ImageTilePassTotal(10));
  EXPECT_EQ(first.zone, ZoneOf(0, 2));
  EXPECT_EQ(RangeOf(first), (Passes{0, 4}));
  const TakenZone second =
      ledger.TakeZone(RenderNode(2), ImageTilePassTotal(1));
  EXPECT_EQ(second.zone, ZoneOf(2, 3));
  EXPECT_EQ(RangeOf(second), (Passes{0, 4}));
  // A zone ends where the image tiles' passes change.
  const TakenZone third =
      ledger.TakeZone(RenderNode(1), ImageTilePassTotal(100));
  EXPECT_EQ(third.zone, ZoneOf(3, 4));
  const TakenZone fourth =
      ledger.TakeZone(RenderNode(1), ImageTilePassTotal(4));
  EXPECT_EQ(fourth.zone, ZoneOf(4, 6));
  EXPECT_EQ(RangeOf(fourth), (Passes{2, 4}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(4));
}

}  // namespace
}  // namespace umbra::coordinator::run
