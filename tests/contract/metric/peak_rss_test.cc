// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the process's RSS now (include/umbra/contract/metric/peak_rss.h).
// The RSS holds the memory the process has touched. So memory touched
// between two reads raises it by about as much.

#include "umbra/contract/metric/peak_rss.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <vector>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::metric {
namespace {

// 64 MiB written grow the RSS by about as much.
TEST(RssTest, GrowsWithTheMemoryTouched) {
  const base::quantity::Bytes before = RssBytes();
  constexpr std::size_t kTouched = std::size_t{64} << 20U;
  const std::vector<std::byte> touched(kTouched, std::byte{1});
  const base::quantity::Bytes during = RssBytes();
  EXPECT_GT(before, base::quantity::Bytes());
  EXPECT_GE(during, before + base::quantity::Bytes(kTouched / 2));
  EXPECT_EQ(touched.size(), kTouched);
}

}  // namespace
}  // namespace umbra::contract::metric
