// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the error that a CPU device fails a commit with, when an id of
// the change set does not apply (include/umbra/device/memory/id_table.h). Each
// change set of tests/device/validation/faulty_change_sets.h must fail with
// kInternal and the message written out there. A GPU device words the fault
// with the same message (include/umbra/device/memory/held_prims.h). The test
// thus shows two things:
//
// - The ids of every kind, textures included, are applied.
// - The fault is named by its kind, its id and the rule it breaks.

#include <gtest/gtest.h>

#include "../validation/faulty_change_sets.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/identity.h"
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
    CpuDevice device(base::quantity::NumaNode{0});
    const auto committed = device.Commit(faulty.changes);
    ASSERT_FALSE(committed.has_value());
    EXPECT_EQ(committed.error().code(), base::core::ErrorCode::kInternal);
    EXPECT_EQ(committed.error().message(), faulty.message);
  }
}

}  // namespace
}  // namespace umbra::device::cpu
