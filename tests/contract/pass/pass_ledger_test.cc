// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the coordinator node's ledger of the passes of one product frame
// (include/umbra/contract/pass/pass_ledger.h). The tests check four
// properties:
//
// 1. The ledger cuts blocks from the passes it has not handed out.
// 2. A render node holds the passes of its blocks until a partial film of
//    them folds.
// 3. A render node that is lost or gone returns exactly the passes it
//    holds. The next blocks take those passes before any new pass.
// 4. A product frame resumed from a checkpoint hands out only the passes it
//    lacks.

#include "umbra/contract/pass/pass_ledger.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>

#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

namespace umbra::contract::pass {
namespace {

using ::umbra::contract::film::PassBatch;
using ::umbra::contract::film::PassRanges;

// A block's passes, as a half-open range: its first pass, and the pass
// after its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// Returns the range of passes of `batch` as a pair, for comparison.
Passes PassesOf(PassBatch batch) { return {batch.first, batch.end}; }

// The ledger cuts blocks in order from the passes it has not handed out.
// Of 5 passes, blocks of 2 and of 4 take passes 0 to 5. The next block is
// empty.
TEST(PassLedgerTest, CutsBlocksInOrderUntilNoPassIsLeft) {
  PassLedger ledger(5);
  EXPECT_EQ(PassesOf(ledger.Take(1, 2)), (Passes{0, 2}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{2, 5}));
  EXPECT_TRUE(ledger.Take(1, 1).IsEmpty());
  EXPECT_EQ(ledger.PassesLeft(), 0U);
}

// A render node holds the passes of its blocks that no partial film has
// folded. Render node 1 takes passes 0 to 4 and 6 to 8, and passes 0 to 3
// fold. It returns pass 3 and passes 6 and 7.
TEST(PassLedgerTest, ARenderNodeHoldsWhatNoFilmOfItHasFolded) {
  PassLedger ledger(8);
  static_cast<void>(ledger.Take(1, 4));
  static_cast<void>(ledger.Take(2, 2));
  static_cast<void>(ledger.Take(1, 2));
  ledger.Folded(1, PassRanges{{.first = 0, .end = 3}});
  EXPECT_EQ(ledger.Return(1),
            (PassRanges{{.first = 3, .end = 4}, {.first = 6, .end = 8}}));
  EXPECT_EQ(ledger.Return(2), (PassRanges{{.first = 4, .end = 6}}));
  EXPECT_EQ(ledger.Return(3), PassRanges());
}

// A render node that is gone returns the passes it held, and they count as
// left. Render node 1 holds passes 1 to 4 after pass 0 folds. Those 3
// passes return.
TEST(PassLedgerTest, ARenderNodeGoneReturnsWhatItHeld) {
  PassLedger ledger(8);
  static_cast<void>(ledger.Take(1, 4));
  static_cast<void>(ledger.Take(2, 4));
  ledger.Folded(1, PassRanges{{.first = 0, .end = 1}});
  EXPECT_EQ(ledger.Return(1), (PassRanges{{.first = 1, .end = 4}}));
  EXPECT_EQ(ledger.PassesLeft(), 3U);
  // A render node that goes twice returns nothing the second time.
  EXPECT_EQ(ledger.Return(1), PassRanges());
}

// The next blocks take returned passes before any pass not handed out. A
// block takes one range at most, so the returned passes 0 and 3 come in two
// blocks.
TEST(PassLedgerTest, ReturnedPassesGoBeforeNewOnes) {
  PassLedger ledger(10);
  static_cast<void>(ledger.Take(1, 2));
  static_cast<void>(ledger.Take(1, 2));
  static_cast<void>(ledger.Take(2, 2));
  ledger.Folded(1, PassRanges{{.first = 1, .end = 3}});
  static_cast<void>(ledger.Return(1));
  // Render node 1 returns passes 0 and 3. Passes 6 to 10 are not handed
  // out yet.
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{0, 1}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{3, 4}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{6, 10}));
  EXPECT_EQ(ledger.PassesLeft(), 0U);
  EXPECT_EQ(ledger.Return(2),
            (PassRanges{{.first = 0, .end = 1}, {.first = 3, .end = 10}}));
}

// A product frame resumed from a checkpoint hands out only the passes it
// lacks. Of 10 passes, the checkpoint holds 0 to 3 and 5 to 7. The blocks
// take passes 3 to 5, then 7 to 10.
TEST(PassLedgerTest, AResumedProductFrameHandsOutOnlyThePassesItLacks) {
  PassLedger ledger(10,
                    PassRanges{{.first = 0, .end = 3}, {.first = 5, .end = 7}});
  EXPECT_EQ(PassesOf(ledger.Take(1, 4)), (Passes{3, 5}));
  EXPECT_EQ(PassesOf(ledger.Take(1, 4)), (Passes{7, 10}));
  EXPECT_EQ(ledger.PassesLeft(), 0U);
  EXPECT_EQ(ledger.Return(1),
            (PassRanges{{.first = 3, .end = 5}, {.first = 7, .end = 10}}));
}

}  // namespace
}  // namespace umbra::contract::pass
