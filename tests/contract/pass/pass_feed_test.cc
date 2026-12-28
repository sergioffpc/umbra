// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the steps in which a device renders the passes of a block
// (include/umbra/contract/pass/pass_feed.h). CPU and GPU devices both stop
// between two steps, so they cut them in the same places: at each multiple of
// 16 passes, and at the block's last pass.

#include "umbra/contract/pass/pass_feed.h"

#include <gtest/gtest.h>

#include "umbra/base/quantity/numbered.h"

namespace umbra::contract::pass {
namespace {

using base::quantity::PassIndex;

// A step ends at the next multiple of 16 passes.
TEST(StepTest, EndsAtTheNextMultipleOf16) {
  EXPECT_EQ(StepEnd(PassIndex(0), PassIndex(100)), PassIndex(16));
  EXPECT_EQ(StepEnd(PassIndex(16), PassIndex(100)), PassIndex(32));
}

// A block that starts between two multiples of 16, as one after a resume
// does, first takes a short step to the next one.
TEST(StepTest, CatchesUpWithTheMultiplesOf16) {
  EXPECT_EQ(StepEnd(PassIndex(5), PassIndex(100)), PassIndex(16));
}

// The last step ends with the block's passes.
TEST(StepTest, EndsWithTheBlock) {
  EXPECT_EQ(StepEnd(PassIndex(96), PassIndex(100)), PassIndex(100));
  EXPECT_EQ(StepEnd(PassIndex(3), PassIndex(7)), PassIndex(7));
}

}  // namespace
}  // namespace umbra::contract::pass
