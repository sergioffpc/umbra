// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the error that a CPU device fails a commit with, when an id of
// the change set does not apply (include/umbra/device/id_table.h). Each
// change set of tests/device/faulty_change_sets.h must fail with kInternal
// and the message written out there. A GPU device words the fault with the
// same message (include/umbra/device/held_prims.h). The test thus shows two
// things:
//
// - The ids of every kind, textures included, are applied.
// - The fault is named by its kind, its id and the rule it breaks.

#include <gtest/gtest.h>

#include "faulty_change_sets.h"
#include "umbra/core/error.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/ext/embree/embree.h"

namespace umbra::device::cpu {
namespace {

// A faulty change set fails the commit with the message both devices share.
// Each case of kFaultyChangeSets fails a fresh CPU device's commit with
// kInternal and the case's message.
TEST(CpuIdFaultTest, FailsAFaultyChangeSetWithTheSharedMessage) {
  ASSERT_TRUE(ext::embree::Initialize().has_value());
  for (const testing::FaultyChangeSet& faulty : testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    CpuDevice device(0);
    const auto committed = device.Commit(faulty.changes);
    ASSERT_FALSE(committed.has_value());
    EXPECT_EQ(committed.error().code(), core::ErrorCode::kInternal);
    EXPECT_EQ(committed.error().message(), faulty.message);
  }
}

}  // namespace
}  // namespace umbra::device::cpu
