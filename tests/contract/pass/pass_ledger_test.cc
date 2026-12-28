// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the coordinator node's ledger of the passes of one product frame
// (include/umbra/contract/pass/pass_ledger.h). The tests check four
// properties:
//
// 1. The ledger cuts blocks from the passes it has not handed out.
// 2. A render node holds the passes of its blocks until a partial film of
//    them folds. The ledger says whether it holds every pass of a film.
// 3. A render node that is lost or gone returns exactly the passes it
//    holds. So does a render node whose device lost some of them. The next
//    blocks take those passes before any new pass.
// 4. A product frame resumed from a checkpoint hands out only the passes it
//    lacks.
// 5. A product cut into zones hands out each zone's passes. Whatever is lost
//    and handed out again, every pass of every image tile folds once.
//
// Most tests hand out one zone, the whole image of kImage. The tests of zones
// count, for each image tile, the passes that fold into it, and expect the
// samples per pixel in each.
// The types check a fifth property, as the file compiles. Take accepts a render
// node, then a count of passes, and nothing else. So the two cannot be swapped
// by mistake.

#include "umbra/contract/pass/pass_ledger.h"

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
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

using ::umbra::base::identity::RenderNodeId;
using ::umbra::base::quantity::ImageTilePassTotal;
using ::umbra::base::quantity::PassCount;
using ::umbra::base::quantity::PassIndex;
using ::umbra::base::quantity::SampleCount;
using ::umbra::contract::film::PassBatch;
using ::umbra::contract::film::PassRanges;
using ::umbra::contract::film::ZonePasses;
using ::umbra::contract::product::Zone;

// The zone of image tiles [first, end).
constexpr Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// The whole image of the tests that hand out one zone: 4 image tiles.
constexpr Zone kImage = ZoneOf(0, 4);
// kImage, as the one zone of a ledger.
constexpr std::array kWholeImage{kImage};

// The passes of `ranges` in kImage.
ZonePasses InImage(const PassRanges& ranges) {
  return ZonePasses(kImage, ranges);
}

// A block is taken for a render node, then a count of passes.
static_assert(std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                  RenderNodeId, PassCount>);
// The two do not swap.
static_assert(!std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                   PassCount, RenderNodeId>);
// A pass's index is no count of passes.
static_assert(!std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                   RenderNodeId, PassIndex>);
// A raw number is neither a render node nor a count.
static_assert(!std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                   std::uint32_t, std::uint32_t>);
static_assert(!std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                   RenderNodeId, std::uint32_t>);
static_assert(!std::is_invocable_v<decltype(&PassLedger::Take), PassLedger&,
                                   std::uint32_t, PassCount>);
// A ledger is made of a count of samples and zones, not of passes or of a
// number.
static_assert(
    std::is_constructible_v<PassLedger, SampleCount, std::span<const Zone>>);
static_assert(
    !std::is_constructible_v<PassLedger, PassCount, std::span<const Zone>>);
static_assert(
    !std::is_constructible_v<PassLedger, std::uint32_t, std::span<const Zone>>);

// A block's passes, as a half-open range: its first pass, and the pass
// after its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// Returns the range of passes of `block` as a pair, for comparison. The block
// is of kImage, or empty.
Passes PassesOf(const Block& block) {
  EXPECT_TRUE(block.IsEmpty() || block.zone == kImage);
  return {block.passes.first.Value(), block.passes.end.Value()};
}

// Returns the range of passes of `block` as a pair, whatever its zone.
Passes RangeOf(const Block& block) {
  return {block.passes.first.Value(), block.passes.end.Value()};
}

// The render node of id `id`.
RenderNodeId RenderNode(std::uint32_t id) { return RenderNodeId{id}; }

// The passes [first, end), as a batch.
PassBatch Batch(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The passes that have folded into each image tile of 8, as the films of a test
// fold them, by the image tile's number.
class FoldedTiles {
 public:
  // Folds `passes` into the image tiles of their zones. Fails the test when an
  // image tile gets a pass that it holds already.
  void Fold(const ZonePasses& passes) {
    for (const film::ZoneRanges& held : passes.zones()) {
      for (auto tile = held.zone.first; tile < held.zone.end; ++tile) {
        PassRanges& folded = tiles_.at(tile.Position());
        const PassCount before = folded.passes();
        folded.Add(held.ranges);
        EXPECT_EQ(folded.passes(), before + held.ranges.passes())
            << "image tile " << tile.Value() << " holds a pass twice";
      }
    }
  }
  // Whether every image tile holds each pass of [0, `passes`).
  [[nodiscard]] bool HasEveryPass(std::uint32_t passes) const {
    for (const PassRanges& folded : tiles_) {
      if (folded != PassRanges{Batch(0, passes)}) {
        return false;
      }
    }
    return true;
  }

 private:
  std::array<PassRanges, 8> tiles_;
};

// The ledger cuts blocks in order from the passes it has not handed out. Of 5
// passes, a block of 2 takes passes 0 and 1. A block of 4 finds only passes 2,
// 3 and 4. The next block is empty.
TEST(PassLedgerTest, CutsBlocksInOrderUntilNoPassIsLeft) {
  PassLedger ledger(SampleCount(5), kWholeImage);
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(2))), (Passes{0, 2}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{2, 5}));
  EXPECT_TRUE(ledger.Take(RenderNode(1), PassCount(1)).IsEmpty());
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
}

// A render node holds the passes of its blocks that no partial film has folded.
// Render node 1 takes passes 0 to 3, 6 and 7, and a film with passes 0 to 2
// folds. When the render node goes, passes 3, 6 and 7 return.
TEST(PassLedgerTest, ARenderNodeHoldsWhatNoFilmOfItHasFolded) {
  PassLedger ledger(SampleCount(8), kWholeImage);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  ledger.Folded(RenderNode(1), InImage(PassRanges{Batch(0, 3)}));
  EXPECT_EQ(ledger.Return(RenderNode(1)),
            InImage(PassRanges{Batch(3, 4), Batch(6, 8)}));
  EXPECT_EQ(ledger.Return(RenderNode(2)), InImage(PassRanges{Batch(4, 6)}));
  EXPECT_EQ(ledger.Return(RenderNode(3)), InImage(PassRanges()));
}

// A render node holds the ranges of a film when it holds each of their passes.
// Render node 1 takes passes 0 to 3, 6 and 7, and render node 2 takes 4 and 5.
// So render node 1 holds passes 1, 2, 6 and 7 together. It does not hold 3 and
// 4 together, since 4 is render node 2's. Once passes 0 and 1 fold, render node
// 1 no longer holds pass 0.
TEST(PassLedgerTest, ARenderNodeHoldsRangesWhenItHoldsEachOfTheirPasses) {
  PassLedger ledger(SampleCount(10), kWholeImage);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), InImage(PassRanges())));
  EXPECT_TRUE(
      ledger.IsHolding(RenderNode(1), InImage(PassRanges{Batch(0, 4)})));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1),
                               InImage(PassRanges{Batch(1, 3), Batch(6, 8)})));
  EXPECT_TRUE(
      ledger.IsHolding(RenderNode(2), InImage(PassRanges{Batch(4, 6)})));
  EXPECT_FALSE(
      ledger.IsHolding(RenderNode(1), InImage(PassRanges{Batch(3, 5)})));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1),
                                InImage(PassRanges{Batch(0, 1), Batch(4, 5)})));
  EXPECT_FALSE(
      ledger.IsHolding(RenderNode(1), InImage(PassRanges{Batch(7, 9)})));
  EXPECT_FALSE(
      ledger.IsHolding(RenderNode(3), InImage(PassRanges{Batch(0, 1)})));
  ledger.Folded(RenderNode(1), InImage(PassRanges{Batch(0, 2)}));
  EXPECT_FALSE(
      ledger.IsHolding(RenderNode(1), InImage(PassRanges{Batch(0, 1)})));
  EXPECT_TRUE(
      ledger.IsHolding(RenderNode(1), InImage(PassRanges{Batch(2, 4)})));
}

// A render node that is gone returns the passes it held, and they count as left
// to hand out. Render node 1 takes passes 0 to 3, and pass 0 folds. The other 3
// return.
TEST(PassLedgerTest, ARenderNodeGoneReturnsWhatItHeld) {
  PassLedger ledger(SampleCount(8), kWholeImage);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(4)));
  ledger.Folded(RenderNode(1), InImage(PassRanges{Batch(0, 1)}));
  EXPECT_EQ(ledger.Return(RenderNode(1)), InImage(PassRanges{Batch(1, 4)}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(12));
  // A render node that goes twice returns nothing the second time.
  EXPECT_EQ(ledger.Return(RenderNode(1)), InImage(PassRanges()));
}

// The next blocks take returned passes before any pass not handed out. A
// block takes one range at most, so the returned passes 0 and 3 come in two
// blocks.
TEST(PassLedgerTest, ReturnedPassesGoBeforeNewOnes) {
  PassLedger ledger(SampleCount(10), kWholeImage);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  ledger.Folded(RenderNode(1), InImage(PassRanges{Batch(1, 3)}));
  static_cast<void>(ledger.Return(RenderNode(1)));
  // Render node 1 returns passes 0 and 3. Passes 6 to 9 are not handed out
  // yet.
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{0, 1}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{3, 4}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))),
            (Passes{6, 10}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
  EXPECT_EQ(ledger.Return(RenderNode(2)),
            InImage(PassRanges{Batch(0, 1), Batch(3, 10)}));
}

// A render node that lost some of its passes returns those alone, and keeps
// holding the rest. Render node 1 holds passes 0 to 5. It says that it lost 2
// and 3, and they return. It then says that it lost 3 to 7. Only 4 and 5
// return, since it holds no other of those. The next block takes passes 2 to 5
// first. Render node 1 still holds 0 and 1.
TEST(PassLedgerTest, ARenderNodeReturnsTheLostPassesItHolds) {
  PassLedger ledger(SampleCount(10), kWholeImage);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(6)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  EXPECT_EQ(ledger.Return(RenderNode(1), InImage(PassRanges{Batch(2, 4)})),
            InImage(PassRanges{Batch(2, 4)}));
  EXPECT_EQ(ledger.Return(RenderNode(1), InImage(PassRanges{Batch(3, 8)})),
            InImage(PassRanges{Batch(4, 6)}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(24));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(8))), (Passes{2, 6}));
  EXPECT_EQ(ledger.Return(RenderNode(1)), InImage(PassRanges{Batch(0, 2)}));
}

// A product frame resumed from a checkpoint hands out only the passes it lacks.
// Of 10 passes, the checkpoint holds 0 to 2, 5 and 6. The blocks take passes 3
// and 4, then 7 to 9.
TEST(PassLedgerTest, AResumedProductFrameHandsOutOnlyThePassesItLacks) {
  PassLedger ledger(SampleCount(10), kWholeImage,
                    InImage(PassRanges{Batch(0, 3), Batch(5, 7)}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(4))), (Passes{3, 5}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(4))),
            (Passes{7, 10}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
  EXPECT_EQ(ledger.Return(RenderNode(1)),
            InImage(PassRanges{Batch(3, 5), Batch(7, 10)}));
}

// A product cut into two zones hands out the passes of the first zone, then
// those of the second. A block holds the passes of one zone.
TEST(PassLedgerTest, HandsOutTheZonesInOrder) {
  constexpr std::array kZones{ZoneOf(0, 4), ZoneOf(4, 8)};
  PassLedger ledger(SampleCount(4), kZones);
  const Block first = ledger.Take(RenderNode(1), PassCount(8));
  EXPECT_EQ(first.zone, ZoneOf(0, 4));
  EXPECT_EQ(first.passes.first, PassIndex(0));
  EXPECT_EQ(first.passes.end, PassIndex(4));
  const Block second = ledger.Take(RenderNode(2), PassCount(3));
  EXPECT_EQ(second.zone, ZoneOf(4, 8));
  EXPECT_EQ(second.passes.end, PassIndex(3));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(4));
  EXPECT_TRUE(ledger.IsHolding(
      RenderNode(1), ZonePasses(ZoneOf(0, 4), PassRanges{Batch(0, 4)})));
  EXPECT_FALSE(ledger.IsHolding(
      RenderNode(1), ZonePasses(ZoneOf(4, 8), PassRanges{Batch(0, 1)})));
  // A part of a zone holds the passes of the zone.
  EXPECT_TRUE(ledger.IsHolding(
      RenderNode(2), ZonePasses(ZoneOf(4, 6), PassRanges{Batch(0, 1)})));
  EXPECT_FALSE(ledger.IsHolding(
      RenderNode(2), ZonePasses(ZoneOf(4, 6), PassRanges{Batch(3, 4)})));
}

// Zones that are a part of the image are handed out, lost and handed out
// again. Render node 1 takes the first zone and part of the second, folds part
// of what it took, and is lost. Render node 2 takes what returns before the
// rest. In the end, every image tile holds each of the 6 passes once.
TEST(PassLedgerTest, FoldsEveryPassOfEveryImageTileOnceAcrossALoss) {
  constexpr std::array kZones{ZoneOf(0, 2), ZoneOf(2, 5), ZoneOf(5, 8)};
  PassLedger ledger(SampleCount(6), kZones);
  FoldedTiles tiles;
  const auto take_and_fold = [&](RenderNodeId render_node, PassCount size) {
    const Block block = ledger.Take(render_node, size);
    const ZonePasses passes(block.zone, PassRanges{block.passes});
    ledger.Folded(render_node, passes);
    tiles.Fold(passes);
    return block;
  };
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(6)));
  const Block lost_half = ledger.Take(RenderNode(1), PassCount(3));
  EXPECT_EQ(lost_half.zone, ZoneOf(2, 5));
  const ZonePasses folded(ZoneOf(0, 2), PassRanges{Batch(0, 2)});
  ledger.Folded(RenderNode(1), folded);
  tiles.Fold(folded);
  static_cast<void>(take_and_fold(RenderNode(2), PassCount(2)));

  ZonePasses returned(ZoneOf(0, 2), PassRanges{Batch(2, 6)});
  returned.Add(ZoneOf(2, 5), PassRanges{Batch(0, 3)});
  EXPECT_EQ(ledger.Return(RenderNode(1)), returned);
  const Block again = take_and_fold(RenderNode(2), PassCount(6));
  EXPECT_EQ(again.zone, ZoneOf(0, 2));
  EXPECT_EQ(again.passes.first, PassIndex(2));
  while (!take_and_fold(RenderNode(2), PassCount(2)).IsEmpty()) {
  }
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(0));
  EXPECT_EQ(ledger.Return(RenderNode(2)), ZonePasses());
  EXPECT_TRUE(tiles.HasEveryPass(6));
}

// A film may hold more passes in some image tiles of a zone than in others,
// as when a device hands over its film in the middle of a zone. What is left of
// the zone returns as it is, and goes out again in blocks that never reach
// past a zone of the ledger. Render node 1 takes the zone [0, 4) with its 8
// passes. Its film folds all of them in image tile 0, and 4 in image tile 1,
// before it is lost.
TEST(PassLedgerTest, HandsOutAgainWhatAFilmLeftOfAZone) {
  constexpr std::array kZones{ZoneOf(0, 4), ZoneOf(4, 8)};
  PassLedger ledger(SampleCount(8), kZones);
  EXPECT_EQ(ledger.Take(RenderNode(1), PassCount(8)).zone, ZoneOf(0, 4));
  ZonePasses folded(ZoneOf(0, 1), PassRanges{Batch(0, 8)});
  folded.Add(ZoneOf(1, 2), PassRanges{Batch(0, 4)});
  ASSERT_TRUE(ledger.IsHolding(RenderNode(1), folded));
  ledger.Folded(RenderNode(1), folded);

  ZonePasses returned(ZoneOf(1, 2), PassRanges{Batch(4, 8)});
  returned.Add(ZoneOf(2, 4), PassRanges{Batch(0, 8)});
  EXPECT_EQ(ledger.Return(RenderNode(1)), returned);
  const Block first = ledger.Take(RenderNode(2), PassCount(8));
  EXPECT_EQ(first.zone, ZoneOf(1, 2));
  EXPECT_EQ(first.passes.first, PassIndex(4));
  EXPECT_EQ(ledger.Take(RenderNode(2), PassCount(8)).zone, ZoneOf(2, 4));
  const Block last = ledger.Take(RenderNode(2), PassCount(8));
  EXPECT_EQ(last.zone, ZoneOf(4, 8));
  EXPECT_EQ(last.passes.end, PassIndex(8));
}

// A render node that loses the passes of one zone returns those alone. It keeps
// what it holds in the other zone.
TEST(PassLedgerTest, ARenderNodeReturnsTheLostPassesOfAZone) {
  constexpr std::array kZones{ZoneOf(0, 4), ZoneOf(4, 8)};
  PassLedger ledger(SampleCount(4), kZones);
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  const ZonePasses lost(ZoneOf(4, 8), PassRanges{Batch(1, 3)});
  EXPECT_EQ(ledger.Return(RenderNode(1), lost), lost);
  ZonePasses kept(ZoneOf(0, 4), PassRanges{Batch(0, 4)});
  kept.Add(ZoneOf(4, 8), PassRanges{Batch(0, 1), Batch(3, 4)});
  EXPECT_EQ(ledger.Return(RenderNode(1)), kept);
}

// A product frame resumed from a checkpoint whose zones hold different passes
// hands out only what each zone lacks: the passes 3 and 4 of the first zone,
// then the second zone whole.
TEST(PassLedgerTest, AResumedProductFrameHandsOutWhatEachZoneLacks) {
  constexpr std::array kZones{ZoneOf(0, 4), ZoneOf(4, 8)};
  PassLedger ledger(SampleCount(5), kZones,
                    ZonePasses(ZoneOf(0, 4), PassRanges{Batch(0, 3)}));
  const Block first = ledger.Take(RenderNode(1), PassCount(8));
  EXPECT_EQ(first.zone, ZoneOf(0, 4));
  EXPECT_EQ(first.passes.first, PassIndex(3));
  EXPECT_EQ(first.passes.end, PassIndex(5));
  const Block second = ledger.Take(RenderNode(1), PassCount(8));
  EXPECT_EQ(second.zone, ZoneOf(4, 8));
  EXPECT_EQ(second.passes.end, PassIndex(5));
  EXPECT_TRUE(ledger.Take(RenderNode(1), PassCount(8)).IsEmpty());
}

// A zone handed out by its work holds as many image tiles as the work covers,
// each with every pass left of them, and at least one. The image is 8 image
// tiles of 4 passes. Work of 10 passes of image tiles covers 2 image tiles,
// and work of 1 still gives one. Image tiles 4 to 7 hold 2 passes already, so
// work of 4 covers 2 of them.
TEST(PassLedgerTest, CutsAZoneOfTheImageTilesThatItsWorkCovers) {
  constexpr std::array kImageOf8{ZoneOf(0, 8)};
  PassLedger ledger(SampleCount(4), kImageOf8,
                    ZonePasses(ZoneOf(4, 8), PassRanges{Batch(0, 2)}));
  const Block first = ledger.TakeZone(RenderNode(1), ImageTilePassTotal(10));
  EXPECT_EQ(first.zone, ZoneOf(0, 2));
  EXPECT_EQ(RangeOf(first), (Passes{0, 4}));
  const Block second = ledger.TakeZone(RenderNode(2), ImageTilePassTotal(1));
  EXPECT_EQ(second.zone, ZoneOf(2, 3));
  EXPECT_EQ(RangeOf(second), (Passes{0, 4}));
  // A zone ends where the image tiles' passes change.
  const Block third = ledger.TakeZone(RenderNode(1), ImageTilePassTotal(100));
  EXPECT_EQ(third.zone, ZoneOf(3, 4));
  const Block fourth = ledger.TakeZone(RenderNode(1), ImageTilePassTotal(4));
  EXPECT_EQ(fourth.zone, ZoneOf(4, 6));
  EXPECT_EQ(RangeOf(fourth), (Passes{2, 4}));
  EXPECT_EQ(ledger.PassesLeft(), ImageTilePassTotal(4));
}

}  // namespace
}  // namespace umbra::contract::pass
