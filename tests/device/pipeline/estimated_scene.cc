// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that what a device holds lies within its estimate
// (tests/device/pipeline/estimated_scene.h).

#include "estimated_scene.h"

#include <gtest/gtest.h>

#include <cstddef>

#include "umbra/base/quantity/quantity.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/shared/metric/byte_range.h"
#include "umbra/shared/metric/commit_figures.h"

namespace umbra::device::pipeline::testing {

void ExpectHeldWithin(const MemoryEstimate& estimate,
                      const shared::metric::HeldByKind& held) {
  const shared::metric::RangeByKind ranges = estimate.ByKind();
  for (std::size_t kind = 0; kind < shared::metric::kMemoryKinds; ++kind) {
    const shared::metric::ByteRange range = ranges.ranges.at(kind);
    const base::quantity::Bytes bytes = held.bytes.at(kind);
    EXPECT_TRUE(range.Contains(bytes))
        << shared::metric::kMemoryKindNames.at(kind) << ": " << bytes.Value()
        << " bytes held, estimated " << range.minimum.Value() << " to "
        << range.maximum.Value();
  }
}

}  // namespace umbra::device::pipeline::testing
