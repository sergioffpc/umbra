// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the progress of a product frame on the coordinator
// (include/umbra/coordinator/product_progress.h): the passes folded plus,
// per render node, the passes its heartbeats say its devices finished that
// no film folded holds yet. It advances with each heartbeat between two
// films, counts a pass once whether its heartbeat or its film comes first,
// and takes a lost render node's finished, unsent passes back off.

#include "umbra/coordinator/product_progress.h"

#include <gtest/gtest.h>

#include "umbra/core/progress.h"

namespace umbra::coordinator {
namespace {

TEST(ProductProgressTest, AdvancesWithHeartbeatsBetweenFilms) {
  ProductProgress progress;
  EXPECT_EQ(progress.passes(), 0U);
  progress.Heard(1, 2);
  EXPECT_EQ(progress.passes(), 2U);
  progress.Heard(1, 4);
  EXPECT_EQ(progress.passes(), 4U);
  // A film of 3 of the 4: the fourth is still finished and unsent.
  progress.Folded(1, 3);
  EXPECT_EQ(progress.passes(), 4U);
  progress.Heard(1, 6);
  EXPECT_EQ(progress.passes(), 6U);
  progress.Folded(1, 3);
  EXPECT_EQ(progress.passes(), 6U);
}

TEST(ProductProgressTest, CountsAPassOnceWhicheverComesFirst) {
  ProductProgress progress;
  // The film arrives before the heartbeat that reports its passes.
  progress.Folded(1, 3);
  EXPECT_EQ(progress.passes(), 3U);
  progress.Heard(1, 2);
  EXPECT_EQ(progress.passes(), 3U);
  progress.Heard(1, 5);
  EXPECT_EQ(progress.passes(), 5U);
  // A second render node, its film after its heartbeat.
  progress.Heard(2, 3);
  EXPECT_EQ(progress.passes(), 8U);
  progress.Folded(2, 3);
  EXPECT_EQ(progress.passes(), 8U);
}

TEST(ProductProgressTest, TakesALostRenderNodesUnsentPassesOff) {
  ProductProgress progress;
  progress.Heard(1, 4);
  progress.Folded(1, 2);
  progress.Heard(2, 1);
  EXPECT_EQ(progress.passes(), 5U);
  // Render node 1 is lost with 2 finished passes unsent; the 2 folded stay.
  progress.Lost(1);
  EXPECT_EQ(progress.passes(), 3U);
  // A late heartbeat of the lost render node counts nothing.
  progress.Heard(1, 6);
  EXPECT_EQ(progress.passes(), 3U);
  // Its passes render again on render node 2, and count again.
  progress.Heard(2, 3);
  EXPECT_EQ(progress.passes(), 5U);
}

TEST(ProductProgressTest, KeepsItsPhaseInStep) {
  core::ProgressPhase phase("Rendering beauty.exr", "spp");
  {
    ProductProgress progress(&phase);
    progress.Heard(1, 4);
    progress.Folded(1, 2);
    progress.Heard(2, 3);
    progress.Lost(1);
  }
  static_cast<void>(phase.Finish());
  // The 2 folded and render node 2's 3: what the phase counted.
  EXPECT_EQ(phase.Work(), 5U);
}

}  // namespace
}  // namespace umbra::coordinator
