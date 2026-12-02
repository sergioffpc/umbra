// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that a Bell loses no ring: a ring between the waiter's read of the
// count and its wait ends the wait at once, and a ring from another thread
// ends the wait, whether it comes before the wait begins or while it
// lasts. The first property is what lets a waiter look at what it waits
// for between the two, holding no lock, and still never sleep through a
// change it did not see.

#include "umbra/core/bell.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <thread>

namespace umbra::core {
namespace {

TEST(BellTest, ARingSinceTheCountWasReadEndsTheWaitAtOnce) {
  Bell bell;
  const std::uint32_t seen = bell.rings();
  bell.Ring();

  // Would block forever, on this thread alone, had the ring been lost.
  bell.AwaitRingAfter(seen);

  EXPECT_NE(bell.rings(), seen);
}

TEST(BellTest, ARingWakesAThreadThatWaits) {
  Bell bell;
  std::atomic<bool> changed{false};
  const std::uint32_t seen = bell.rings();
  std::jthread waiter([&] {
    // What it waits for, looked at between the read and the wait.
    std::uint32_t at = seen;
    while (!changed.load(std::memory_order_acquire)) {
      bell.AwaitRingAfter(at);
      at = bell.rings();
    }
  });

  changed.store(true, std::memory_order_release);
  bell.Ring();
  waiter.join();

  EXPECT_NE(bell.rings(), seen);
}

}  // namespace
}  // namespace umbra::core
