// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the words that say what took a device's memory
// (include/umbra/contract/metric/commit_figures.h). When a device runs out of
// memory, the user reads them to learn what to cut. So they name the largest
// kinds first, and leave out the kinds that hold nothing.

#include "umbra/contract/metric/commit_figures.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::metric {
namespace {

constexpr base::quantity::Bytes kMiB(std::uint64_t{1} << 20U);

// What a GPU holds when its textures fill it: textures 9 MiB, structures 3 MiB,
// points 1 MiB and cameras 0.5 MiB.
HeldByKind FullOfTextures() {
  HeldByKind held;
  held.at(MemoryKind::kPoints) = kMiB;
  held.at(MemoryKind::kStructures) = kMiB * 3U;
  held.at(MemoryKind::kTextures) = kMiB * 9U;
  held.at(MemoryKind::kCameras) = kMiB / 2U;
  return held;
}

// The text names the bytes held, of the capacity, then the three largest kinds,
// largest first.
TEST(HeldTextTest, NamesTheLargestKindsLargestFirst) {
  EXPECT_EQ(HeldText(FullOfTextures(), kMiB * 16U),
            "13.5 MiB of its 16 MiB: textures 9 MiB, structures 3 MiB, "
            "points 1 MiB");
}

// Without a capacity, the text names the bytes held alone.
TEST(HeldTextTest, LeavesOutAnUnknownCapacity) {
  EXPECT_EQ(HeldText(FullOfTextures(), std::nullopt),
            "13.5 MiB: textures 9 MiB, structures 3 MiB, points 1 MiB");
}

// The kinds that hold nothing are left out, however few kinds hold bytes.
TEST(HeldTextTest, LeavesOutTheKindsThatHoldNothing) {
  HeldByKind held;
  held.at(MemoryKind::kPaths) = kMiB * 2U;
  EXPECT_EQ(HeldText(held, std::nullopt), "2 MiB: paths 2 MiB");
}

// A device that holds nothing says so with no kind.
TEST(HeldTextTest, SaysNothingOfKindsWhenNothingIsHeld) {
  EXPECT_EQ(HeldText(HeldByKind(), std::nullopt), "0 B");
}

}  // namespace
}  // namespace umbra::contract::metric
