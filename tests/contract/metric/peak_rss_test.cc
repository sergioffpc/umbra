// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the process's RSS now (include/umbra/contract/metric/peak_rss.h).
// The RSS counts the pages of the process that are in RAM, and a page gets
// there as the process first uses it. So using more memory between two reads
// has to raise the RSS by about as much.

#include "umbra/contract/metric/peak_rss.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <span>
#include <vector>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::metric {
namespace {

// 64 MiB written grow the RSS by about as much.
//
// The RAM holds a page of the process only once the process writes to it.
// So the test writes one byte of every page. The writes go through volatile,
// which the compiler must keep: a fill that nothing reads afterwards is code
// the compiler may delete, with its allocation, and then no page is written.
// 4 KiB is the smallest page Linux uses, so a write every 4 KiB reaches every
// page, whatever their size.
TEST(RssTest, GrowsWithTheMemoryTouched) {
  const base::quantity::Bytes before = RssBytes();
  constexpr std::size_t kTouched = std::size_t{64} << 20U;
  constexpr std::size_t kSmallestPage = std::size_t{4} << 10U;
  std::vector<std::byte> touched(kTouched);
  const std::span<volatile std::byte> pages(touched);
  for (std::size_t offset = 0; offset < kTouched; offset += kSmallestPage) {
    pages[offset] = std::byte{1};
  }
  const base::quantity::Bytes during = RssBytes();
  EXPECT_GT(before, base::quantity::Bytes());
  EXPECT_GE(during, before + base::quantity::Bytes(kTouched / 2));
}

}  // namespace
}  // namespace umbra::contract::metric
