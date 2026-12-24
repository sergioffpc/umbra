// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the error with which a CPU device refuses a change set whose ids are
// wrong, such as an update of a prim that the device does not hold
// (include/umbra/device/memory/id_table.h). Such a change set means that the
// device and the render delegate disagree on what the device holds, and the
// device would render the wrong prim.
//
// Each change set of tests/device/validation/faulty_change_sets.h must fail
// with kInternal, and with the message written there. A GPU device gives the
// same message (include/umbra/device/memory/held_prims.h). So the test shows
// two things:
//
// - the ids of every kind of prim are applied, textures included;
// - the message names the kind, the id and the rule that it breaks.

#include <gtest/gtest.h>

#include "../validation/faulty_change_sets.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/device/cpu/cpu_device.h"

namespace umbra::device::cpu {
namespace {

// A faulty change set fails the commit with the message both devices share.
// Each case of kFaultyChangeSets fails a fresh CPU device's commit with
// kInternal and the case's message.
TEST(CpuIdFaultTest, FailsAFaultyChangeSetWithTheSharedMessage) {
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  for (const validation::testing::FaultyChangeSet& faulty :
       validation::testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    CpuDevice device(base::identity::NumaNode{0});
    const auto committed = device.Commit(faulty.changes);
    ASSERT_FALSE(committed.has_value());
    EXPECT_EQ(committed.error().code(), base::core::ErrorCode::kInternal);
    EXPECT_EQ(committed.error().message(), faulty.message);
  }
}

}  // namespace
}  // namespace umbra::device::cpu
