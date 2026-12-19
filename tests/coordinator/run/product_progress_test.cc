// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the progress of a product frame on the coordinator node
// (include/umbra/coordinator/run/product_progress.h). The progress counts the
// passes folded. It adds, for each render node, the passes that its
// heartbeats report finished and that no folded partial film holds yet. The
// progress is the work of the product's phase, which the phase's
// "Rendering <file>" line shows.
//
// The tests check three properties:
//
// 1. The progress advances with each heartbeat between two partial films.
// 2. A pass counts once, whether its heartbeat or its partial film comes
//    first.
// 3. A lost render node's finished, unsent passes leave the count.

#include "umbra/coordinator/run/product_progress.h"

#include <gtest/gtest.h>

#include "umbra/base/diagnostic/progress.h"

namespace umbra::coordinator::run {
namespace {

// The progress advances with each heartbeat between two partial films. A
// heartbeat of 2 finished passes counts 2 before any partial film folds.
TEST(ProductProgressTest, AdvancesWithHeartbeatsBetweenFilms) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  EXPECT_EQ(phase.Work(), 0U);
  progress.Heard(1, 2);
  EXPECT_EQ(phase.Work(), 2U);
  progress.Heard(1, 4);
  EXPECT_EQ(phase.Work(), 4U);
  // A partial film folds 3 of the 4 passes. The fourth is finished and
  // still unsent.
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 4U);
  progress.Heard(1, 6);
  EXPECT_EQ(phase.Work(), 6U);
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 6U);
  static_cast<void>(phase.Finish());
}

// A pass counts once, whether its heartbeat or its partial film comes
// first. Render node 1 sends its partial film first, render node 2 its
// heartbeat.
TEST(ProductProgressTest, CountsAPassOnceWhicheverComesFirst) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  // The partial film arrives before the heartbeat that reports its passes.
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(1, 2);
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(1, 5);
  EXPECT_EQ(phase.Work(), 5U);
  // A second render node sends its partial film after its heartbeat.
  progress.Heard(2, 3);
  EXPECT_EQ(phase.Work(), 8U);
  progress.Folded(2, 3);
  EXPECT_EQ(phase.Work(), 8U);
  static_cast<void>(phase.Finish());
}

// A lost render node's finished, unsent passes leave the count. Its folded
// passes stay.
TEST(ProductProgressTest, TakesALostRenderNodesUnsentPassesOff) {
  base::diagnostic::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  progress.Heard(1, 4);
  progress.Folded(1, 2);
  progress.Heard(2, 1);
  EXPECT_EQ(phase.Work(), 5U);
  // Render node 1 is lost with 2 finished passes unsent. The 2 folded
  // passes stay.
  progress.Lost(1);
  EXPECT_EQ(phase.Work(), 3U);
  // A late heartbeat of the lost render node counts nothing.
  progress.Heard(1, 6);
  EXPECT_EQ(phase.Work(), 3U);
  // Render node 2 renders the lost passes again, and they count again.
  progress.Heard(2, 3);
  EXPECT_EQ(phase.Work(), 5U);
  static_cast<void>(phase.Finish());
}

}  // namespace
}  // namespace umbra::coordinator::run
