// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the figures of a render
// (include/umbra/contract/metric/frame_statistics.h). The bytes of the host
// copies go under the memory kinds of the same names, so that an error can
// name the bytes of a frame's changes as a device's bytes are named.

#include "umbra/contract/metric/frame_statistics.h"

#include <gtest/gtest.h>

#include <cstdint>

#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"

namespace umbra::contract::metric {
namespace {

constexpr base::quantity::Bytes kMiB(std::uint64_t{1} << 20U);

// The host copies' bytes go under the kinds of the same names.
TEST(HostCopyKindsTest, PutsEachHostCopyUnderItsKind) {
  const HostCopyStatistics copies{
      .points = kMiB * 4U,
      .indices = kMiB * 2U,
      .primvars = kMiB,
      .instances = kMiB * 3U,
      .materials = kMiB * 5U,
      .lights = kMiB * 6U,
      .cameras = kMiB * 7U,
  };
  const HeldByKind kinds = KindsOf(copies);
  EXPECT_EQ(kinds.at(MemoryKind::kPoints), kMiB * 4U);
  EXPECT_EQ(kinds.at(MemoryKind::kIndices), kMiB * 2U);
  EXPECT_EQ(kinds.at(MemoryKind::kPrimvars), kMiB);
  EXPECT_EQ(kinds.at(MemoryKind::kInstances), kMiB * 3U);
  EXPECT_EQ(kinds.at(MemoryKind::kMaterials), kMiB * 5U);
  EXPECT_EQ(kinds.at(MemoryKind::kLights), kMiB * 6U);
  EXPECT_EQ(kinds.at(MemoryKind::kCameras), kMiB * 7U);
  EXPECT_EQ(kinds.total(), kMiB * 28U);
}

}  // namespace
}  // namespace umbra::contract::metric
