// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a product frame's ledger of passes on the coordinator
// (include/umbra/coordinator/pass_ledger.h): blocks are cut from the
// passes not yet handed out, each render node holds what it was handed
// until a film of it folds, and a render node lost or gone returns what
// it holds, which the next blocks take before any new pass. A product
// frame resumed from a checkpoint hands out only the passes it lacks.

#include "umbra/coordinator/pass_ledger.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <utility>

#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::coordinator {
namespace {

using ::umbra::device::PassBatch;
using ::umbra::device::PassRanges;

// A block's passes, as its first and the one after its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// The passes of `batch`.
Passes PassesOf(PassBatch batch) { return {batch.first, batch.end}; }

TEST(PassLedgerTest, CutsBlocksInOrderUntilNoPassIsLeft) {
  PassLedger ledger(5);
  EXPECT_EQ(PassesOf(ledger.Take(1, 2)), (Passes{0, 2}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{2, 5}));
  EXPECT_TRUE(ledger.Take(1, 1).IsEmpty());
  EXPECT_FALSE(ledger.HasPassesLeft());
}

TEST(PassLedgerTest, ARenderNodeHoldsWhatNoFilmOfItHasFolded) {
  PassLedger ledger(8);
  static_cast<void>(ledger.Take(1, 4));
  static_cast<void>(ledger.Take(2, 2));
  static_cast<void>(ledger.Take(1, 2));
  EXPECT_EQ(ledger.Held(1),
            (PassRanges{{.first = 0, .end = 4}, {.first = 6, .end = 8}}));
  ledger.Folded(1, PassRanges{{.first = 0, .end = 3}});
  EXPECT_EQ(ledger.Held(1),
            (PassRanges{{.first = 3, .end = 4}, {.first = 6, .end = 8}}));
  EXPECT_EQ(ledger.Held(2), (PassRanges{{.first = 4, .end = 6}}));
  EXPECT_EQ(ledger.Held(3), PassRanges());
}

TEST(PassLedgerTest, ARenderNodeGoneReturnsWhatItHeld) {
  PassLedger ledger(8);
  static_cast<void>(ledger.Take(1, 4));
  static_cast<void>(ledger.Take(2, 4));
  ledger.Folded(1, PassRanges{{.first = 0, .end = 1}});
  EXPECT_EQ(ledger.Return(1), (PassRanges{{.first = 1, .end = 4}}));
  EXPECT_EQ(ledger.Held(1), PassRanges());
  EXPECT_TRUE(ledger.HasPassesLeft());
  // A render node gone twice returns nothing the second time.
  EXPECT_EQ(ledger.Return(1), PassRanges());
}

TEST(PassLedgerTest, ReturnedPassesGoBeforeNewOnes) {
  PassLedger ledger(10);
  static_cast<void>(ledger.Take(1, 2));
  static_cast<void>(ledger.Take(1, 2));
  static_cast<void>(ledger.Take(2, 2));
  ledger.Folded(1, PassRanges{{.first = 1, .end = 3}});
  static_cast<void>(ledger.Return(1));
  // Passes 0 and 3 came back; 6 to 10 were never handed out.
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{0, 1}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{3, 4}));
  EXPECT_EQ(PassesOf(ledger.Take(2, 4)), (Passes{6, 10}));
  EXPECT_EQ(ledger.Held(2),
            (PassRanges{{.first = 0, .end = 1}, {.first = 3, .end = 10}}));
  EXPECT_FALSE(ledger.HasPassesLeft());
}

TEST(PassLedgerTest, KnowsWhetherAPassMayStillComeBack) {
  PassLedger ledger(4);
  static_cast<void>(ledger.Take(1, 4));
  EXPECT_TRUE(ledger.IsHeld());
  ledger.Folded(1, PassRanges{{.first = 0, .end = 4}});
  EXPECT_FALSE(ledger.IsHeld());
}

TEST(PassLedgerTest, AResumedProductFrameHandsOutOnlyThePassesItLacks) {
  PassLedger ledger(10,
                    PassRanges{{.first = 0, .end = 3}, {.first = 5, .end = 7}});
  EXPECT_EQ(PassesOf(ledger.Take(1, 4)), (Passes{3, 5}));
  EXPECT_EQ(PassesOf(ledger.Take(1, 4)), (Passes{7, 10}));
  EXPECT_FALSE(ledger.HasPassesLeft());
  EXPECT_EQ(ledger.Held(1),
            (PassRanges{{.first = 3, .end = 5}, {.first = 7, .end = 10}}));
}

}  // namespace
}  // namespace umbra::coordinator
