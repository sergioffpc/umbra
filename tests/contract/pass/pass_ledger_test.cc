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
//
// The types check a fifth property, as the file compiles. Take accepts a render
// node, then a count of passes, and nothing else. So the two cannot be swapped
// by mistake.

#include "umbra/contract/pass/pass_ledger.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>
#include <utility>

#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

namespace umbra::contract::pass {
namespace {

using ::umbra::base::identity::RenderNodeId;
using ::umbra::base::quantity::PassCount;
using ::umbra::base::quantity::PassIndex;
using ::umbra::base::quantity::SampleCount;
using ::umbra::contract::film::PassBatch;
using ::umbra::contract::film::PassRanges;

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
// A ledger is made of a count of samples, not of passes or of a number.
static_assert(std::is_constructible_v<PassLedger, SampleCount>);
static_assert(!std::is_constructible_v<PassLedger, PassCount>);
static_assert(!std::is_constructible_v<PassLedger, std::uint32_t>);

// A block's passes, as a half-open range: its first pass, and the pass
// after its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// Returns the range of passes of `batch` as a pair, for comparison.
Passes PassesOf(PassBatch batch) {
  return {batch.first.Value(), batch.end.Value()};
}

// The render node of id `id`.
RenderNodeId RenderNode(std::uint32_t id) { return RenderNodeId{id}; }

// The passes [first, end), as a batch.
PassBatch Batch(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The ledger cuts blocks in order from the passes it has not handed out. Of 5
// passes, a block of 2 takes passes 0 and 1. A block of 4 finds only passes 2,
// 3 and 4. The next block is empty.
TEST(PassLedgerTest, CutsBlocksInOrderUntilNoPassIsLeft) {
  PassLedger ledger(SampleCount(5));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(2))), (Passes{0, 2}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{2, 5}));
  EXPECT_TRUE(ledger.Take(RenderNode(1), PassCount(1)).IsEmpty());
  EXPECT_EQ(ledger.PassesLeft(), PassCount(0));
}

// A render node holds the passes of its blocks that no partial film has folded.
// Render node 1 takes passes 0 to 3, 6 and 7, and a film with passes 0 to 2
// folds. When the render node goes, passes 3, 6 and 7 return.
TEST(PassLedgerTest, ARenderNodeHoldsWhatNoFilmOfItHasFolded) {
  PassLedger ledger(SampleCount(8));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  ledger.Folded(RenderNode(1), PassRanges{Batch(0, 3)});
  EXPECT_EQ(ledger.Return(RenderNode(1)),
            (PassRanges{Batch(3, 4), Batch(6, 8)}));
  EXPECT_EQ(ledger.Return(RenderNode(2)), (PassRanges{Batch(4, 6)}));
  EXPECT_EQ(ledger.Return(RenderNode(3)), PassRanges());
}

// A render node holds the ranges of a film when it holds each of their passes.
// Render node 1 takes passes 0 to 3, 6 and 7, and render node 2 takes 4 and 5.
// So render node 1 holds passes 1, 2, 6 and 7 together. It does not hold 3 and
// 4 together, since 4 is render node 2's. Once passes 0 and 1 fold, render node
// 1 no longer holds pass 0.
TEST(PassLedgerTest, ARenderNodeHoldsRangesWhenItHoldsEachOfTheirPasses) {
  PassLedger ledger(SampleCount(10));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), PassRanges()));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), PassRanges{Batch(0, 4)}));
  EXPECT_TRUE(
      ledger.IsHolding(RenderNode(1), PassRanges{Batch(1, 3), Batch(6, 8)}));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(2), PassRanges{Batch(4, 6)}));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), PassRanges{Batch(3, 5)}));
  EXPECT_FALSE(
      ledger.IsHolding(RenderNode(1), PassRanges{Batch(0, 1), Batch(4, 5)}));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), PassRanges{Batch(7, 9)}));
  EXPECT_FALSE(ledger.IsHolding(RenderNode(3), PassRanges{Batch(0, 1)}));
  ledger.Folded(RenderNode(1), PassRanges{Batch(0, 2)});
  EXPECT_FALSE(ledger.IsHolding(RenderNode(1), PassRanges{Batch(0, 1)}));
  EXPECT_TRUE(ledger.IsHolding(RenderNode(1), PassRanges{Batch(2, 4)}));
}

// A render node that is gone returns the passes it held, and they count as left
// to hand out. Render node 1 takes passes 0 to 3, and pass 0 folds. The other 3
// return.
TEST(PassLedgerTest, ARenderNodeGoneReturnsWhatItHeld) {
  PassLedger ledger(SampleCount(8));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(4)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(4)));
  ledger.Folded(RenderNode(1), PassRanges{Batch(0, 1)});
  EXPECT_EQ(ledger.Return(RenderNode(1)), (PassRanges{Batch(1, 4)}));
  EXPECT_EQ(ledger.PassesLeft(), PassCount(3));
  // A render node that goes twice returns nothing the second time.
  EXPECT_EQ(ledger.Return(RenderNode(1)), PassRanges());
}

// The next blocks take returned passes before any pass not handed out. A
// block takes one range at most, so the returned passes 0 and 3 come in two
// blocks.
TEST(PassLedgerTest, ReturnedPassesGoBeforeNewOnes) {
  PassLedger ledger(SampleCount(10));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(2)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  ledger.Folded(RenderNode(1), PassRanges{Batch(1, 3)});
  static_cast<void>(ledger.Return(RenderNode(1)));
  // Render node 1 returns passes 0 and 3. Passes 6 to 9 are not handed out
  // yet.
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{0, 1}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))), (Passes{3, 4}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(4))),
            (Passes{6, 10}));
  EXPECT_EQ(ledger.PassesLeft(), PassCount(0));
  EXPECT_EQ(ledger.Return(RenderNode(2)),
            (PassRanges{Batch(0, 1), Batch(3, 10)}));
}

// A render node that lost some of its passes returns those alone, and keeps
// holding the rest. Render node 1 holds passes 0 to 5. It says that it lost 2
// and 3, and they return. It then says that it lost 3 to 7. Only 4 and 5
// return, since it holds no other of those. The next block takes passes 2 to 5
// first. Render node 1 still holds 0 and 1.
TEST(PassLedgerTest, ARenderNodeReturnsTheLostPassesItHolds) {
  PassLedger ledger(SampleCount(10));
  static_cast<void>(ledger.Take(RenderNode(1), PassCount(6)));
  static_cast<void>(ledger.Take(RenderNode(2), PassCount(2)));
  EXPECT_EQ(ledger.Return(RenderNode(1), PassRanges{Batch(2, 4)}),
            (PassRanges{Batch(2, 4)}));
  EXPECT_EQ(ledger.Return(RenderNode(1), PassRanges{Batch(3, 8)}),
            (PassRanges{Batch(4, 6)}));
  EXPECT_EQ(ledger.PassesLeft(), PassCount(6));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(2), PassCount(8))), (Passes{2, 6}));
  EXPECT_EQ(ledger.Return(RenderNode(1)), (PassRanges{Batch(0, 2)}));
}

// A product frame resumed from a checkpoint hands out only the passes it lacks.
// Of 10 passes, the checkpoint holds 0 to 2, 5 and 6. The blocks take passes 3
// and 4, then 7 to 9.
TEST(PassLedgerTest, AResumedProductFrameHandsOutOnlyThePassesItLacks) {
  PassLedger ledger(SampleCount(10), PassRanges{Batch(0, 3), Batch(5, 7)});
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(4))), (Passes{3, 5}));
  EXPECT_EQ(PassesOf(ledger.Take(RenderNode(1), PassCount(4))),
            (Passes{7, 10}));
  EXPECT_EQ(ledger.PassesLeft(), PassCount(0));
  EXPECT_EQ(ledger.Return(RenderNode(1)),
            (PassRanges{Batch(3, 5), Batch(7, 10)}));
}

}  // namespace
}  // namespace umbra::contract::pass
