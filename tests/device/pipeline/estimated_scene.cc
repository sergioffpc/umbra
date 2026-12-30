// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The check that what a device holds lies within its estimate
// (tests/device/pipeline/estimated_scene.h).

#include "estimated_scene.h"

#include <gtest/gtest.h>

#include <cstddef>

#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/device/pipeline/memory_estimate.h"

namespace umbra::device::pipeline::testing {

void ExpectHeldWithin(const MemoryEstimate& estimate,
                      const contract::metric::HeldByKind& held) {
  const contract::metric::RangeByKind ranges = estimate.ByKind();
  for (std::size_t kind = 0; kind < contract::metric::kMemoryKinds; ++kind) {
    const contract::metric::ByteRange range = ranges.ranges.at(kind);
    const base::quantity::Bytes bytes = held.bytes.at(kind);
    EXPECT_TRUE(range.Contains(bytes))
        << contract::metric::kMemoryKindNames.at(kind) << ": " << bytes.Value()
        << " bytes held, estimated " << range.minimum.Value() << " to "
        << range.maximum.Value();
  }
}

}  // namespace umbra::device::pipeline::testing
