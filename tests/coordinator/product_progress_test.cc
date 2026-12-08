// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the progress of a product frame on the coordinator
// (include/umbra/coordinator/product_progress.h): the passes folded plus,
// per render node, the passes its heartbeats say its devices finished that
// no film folded holds yet. It advances with each heartbeat between two
// films, counts a pass once whether its heartbeat or its film comes first,
// and takes a lost render node's finished, unsent passes back off, all
// as the work of its phase, which its "Rendering <file>" line shows.

#include "umbra/coordinator/product_progress.h"

#include <gtest/gtest.h>

#include "umbra/core/progress.h"

namespace umbra::coordinator {
namespace {

TEST(ProductProgressTest, AdvancesWithHeartbeatsBetweenFilms) {
  core::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  EXPECT_EQ(phase.Work(), 0U);
  progress.Heard(1, 2);
  EXPECT_EQ(phase.Work(), 2U);
  progress.Heard(1, 4);
  EXPECT_EQ(phase.Work(), 4U);
  // A film of 3 of the 4: the fourth is still finished and unsent.
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 4U);
  progress.Heard(1, 6);
  EXPECT_EQ(phase.Work(), 6U);
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 6U);
  static_cast<void>(phase.Finish());
}

TEST(ProductProgressTest, CountsAPassOnceWhicheverComesFirst) {
  core::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  // The film arrives before the heartbeat that reports its passes.
  progress.Folded(1, 3);
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(1, 2);
  EXPECT_EQ(phase.Work(), 3U);
  progress.Heard(1, 5);
  EXPECT_EQ(phase.Work(), 5U);
  // A second render node, its film after its heartbeat.
  progress.Heard(2, 3);
  EXPECT_EQ(phase.Work(), 8U);
  progress.Folded(2, 3);
  EXPECT_EQ(phase.Work(), 8U);
  static_cast<void>(phase.Finish());
}

TEST(ProductProgressTest, TakesALostRenderNodesUnsentPassesOff) {
  core::ProgressPhase phase("Rendering beauty.exr", "spp");
  ProductProgress progress(&phase);
  progress.Heard(1, 4);
  progress.Folded(1, 2);
  progress.Heard(2, 1);
  EXPECT_EQ(phase.Work(), 5U);
  // Render node 1 is lost with 2 finished passes unsent; the 2 folded stay.
  progress.Lost(1);
  EXPECT_EQ(phase.Work(), 3U);
  // A late heartbeat of the lost render node counts nothing.
  progress.Heard(1, 6);
  EXPECT_EQ(phase.Work(), 3U);
  // Its passes render again on render node 2, and count again.
  progress.Heard(2, 3);
  EXPECT_EQ(phase.Work(), 5U);
  static_cast<void>(phase.Finish());
}

}  // namespace
}  // namespace umbra::coordinator
