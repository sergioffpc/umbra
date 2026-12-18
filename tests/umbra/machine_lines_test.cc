// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the machine's lines under a phase's line on a terminal
// (apps/umbra/machine_lines.h). The tests build samples by hand, a known
// time apart, and check the line's text:
// - the arrows and the directions left out when they are zero;
// - the rates, formatted as the log formats them, with one unit for both
//   directions when they share it;
// - the share of the time blocked, capped at 100%, and left out without a
//   source;
// - a resource left out until it has had traffic since the phase began;
// - the window of the last second, over a ring of samples.

#include "machine_lines.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "umbra/core/machine_sample.h"
#include "umbra/core/quantity.h"

namespace umbra::umbra {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;
using ::umbra::core::IoCounters;
using ::umbra::core::MachineSample;
using ::umbra::diagnostics::IoLine;
using ::umbra::diagnostics::SampleWindow;
using Clock = std::chrono::steady_clock;

// The time of the phase's first sample.
const Clock::time_point kStart = Clock::time_point(std::chrono::hours(1));

// Counters of `in` and `out` bytes, blocked for `blocked`.
IoCounters Io(std::uint64_t in, std::uint64_t out,
              std::optional<microseconds> blocked = std::nullopt) {
  return {.in = core::Bytes(in), .out = core::Bytes(out), .blocked = blocked};
}

// A sample at `after` past kStart, with no counters.
MachineSample At(milliseconds after) {
  return {.time = kStart + after,
          .block_io = {},
          .network_mounts = {},
          .cluster_link = {}};
}

TEST(IoLine, ShowsEachResourceWithItsRatesAndItsShareBlocked) {
  MachineSample first = At(milliseconds(0));
  first.block_io = Io(0, 0, microseconds(0));
  first.network_mounts = Io(0, 0, microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.block_io = Io(150'000'000, 30'000'000, microseconds(350'000));
  last.network_mounts = Io(90'000'000, 0, microseconds(600'000));
  last.cluster_link = Io(1'100'000'000, 4'000'000, microseconds(20'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window),
            "block IO ↓150.0 ↑30.0 MB/s, 35% blocked · network mounts "
            "↓90.0 MB/s, 60% blocked · cluster link ↓1.1 GB/s ↑4.0 MB/s, 2% "
            "blocked");
}

TEST(IoLine, LeavesOutTheShareBlockedWithoutItsSource) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0);
  MachineSample last = At(milliseconds(500));
  last.network_mounts = Io(0, 2'000'000);
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network mounts ↑4.0 MB/s");
}

TEST(IoLine, CapsTheShareBlockedAt100Percent) {
  MachineSample first = At(milliseconds(0));
  first.network_mounts = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.network_mounts = Io(1000, 0, microseconds(3'000'000));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "network mounts ↓1.0 kB/s, 100% blocked");
}

TEST(IoLine, LeavesOutAResourceWithoutTrafficSinceThePhaseBegan) {
  MachineSample first = At(milliseconds(0));
  first.block_io = Io(500, 500, microseconds(0));
  first.cluster_link = Io(0, 0, microseconds(0));
  MachineSample last = At(milliseconds(1000));
  last.block_io = Io(500, 500, microseconds(100'000));
  last.cluster_link = Io(0, 1000, microseconds(0));
  SampleWindow window(first);
  window.Add(last);

  EXPECT_EQ(IoLine(window), "cluster link ↑1.0 kB/s, 0% blocked");
}

TEST(IoLine, IsEmptyWithoutTrafficOrWithASingleSample) {
  MachineSample first = At(milliseconds(0));
  first.block_io = Io(500, 500, microseconds(0));
  SampleWindow window(first);
  EXPECT_EQ(IoLine(window), "");
  window.Add(At(milliseconds(100)));
  EXPECT_EQ(IoLine(window), "");
}

// A resource with traffic earlier in the phase but none in the last second
// still shows, with no rate.
TEST(IoLine, ShowsAResourceIdleInTheLastSecondWithoutARate) {
  MachineSample first = At(milliseconds(0));
  first.block_io = Io(0, 0, microseconds(0));
  SampleWindow window(first);
  for (int tenth = 1; tenth <= 30; ++tenth) {
    MachineSample sample = At(milliseconds(100 * tenth));
    sample.block_io = Io(1000, 0, microseconds(0));
    window.Add(sample);
  }

  EXPECT_EQ(IoLine(window), "block IO 0.0 B/s, 0% blocked");
}

// The rates are over the last second: the window drops the samples older
// than a second before the newest.
TEST(SampleWindow, KeepsTheLastSecond) {
  MachineSample first = At(milliseconds(0));
  first.block_io = Io(0, 0);
  SampleWindow window(first);
  for (std::uint64_t tenth = 1; tenth <= 20; ++tenth) {
    MachineSample sample = At(milliseconds(100 * tenth));
    // 1 MB in each of the first ten tenths, 2 MB in each of the next ten.
    const std::uint64_t mb = tenth <= 10 ? tenth : 10 + (2 * (tenth - 10));
    sample.block_io = Io(mb * 1'000'000, 0);
    window.Add(sample);
  }

  EXPECT_EQ(window.oldest().time, kStart + milliseconds(1000));
  EXPECT_EQ(window.first().time, kStart);
  EXPECT_EQ(IoLine(window), "block IO ↓20.0 MB/s");
}

}  // namespace
}  // namespace umbra::umbra
