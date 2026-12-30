// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the two watches by which an end of a connection holds the other lost
// (include/umbra/network/protocol/liveness.h). Both ends use them: a render
// node for its coordinator node, and the coordinator node for each of its
// render nodes. The tests move a clock of their own
// (tests/network/protocol/manual_clock.h), so 5 s take no time. They check
// three properties:
//
// - A silence is long once it lasts more than kSilence, and a message heard
//   starts it over.
// - A send is stuck once something has been due for more than kSilence with no
//   byte written. Bytes that leave start the time over, however slowly.
// - The time of a send counts from a look, never from before it. So a watcher
//   that comes late blames no send for its own delay.

#include "umbra/network/protocol/liveness.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "manual_clock.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::network::protocol {
namespace {

using ::umbra::base::quantity::Bytes;

// A silence is long once it lasts more than kSilence, and not at kSilence
// itself. The watch starts as if it has just heard the peer.
TEST(SilenceWatchTest, ASilenceIsLongOnceItLastsMoreThanKSilence) {
  ManualClock time;
  const Clock clock = time.AsClock();
  const SilenceWatch watch(clock);
  EXPECT_FALSE(watch.IsLong());
  time.Advance(kSilence);
  EXPECT_FALSE(watch.IsLong());
  time.Advance(std::chrono::milliseconds(1));
  EXPECT_TRUE(watch.IsLong());
}

// A message heard starts the silence over. The peer is heard after 4 s, so
// 4 s later the silence has lasted 4 s, not 8.
TEST(SilenceWatchTest, AMessageHeardStartsTheSilenceOver) {
  ManualClock time;
  const Clock clock = time.AsClock();
  SilenceWatch watch(clock);
  time.Advance(std::chrono::seconds(4));
  watch.Heard();
  time.Advance(std::chrono::seconds(4));
  EXPECT_FALSE(watch.IsLong());
  time.Advance(std::chrono::seconds(2));
  EXPECT_TRUE(watch.IsLong());
}

// A send is stuck once something has been due for more than kSilence, and no
// byte has been written meanwhile.
TEST(ProgressWatchTest, ASendWithNoByteWrittenForMoreThanKSilenceIsLong) {
  ManualClock time;
  const Clock clock = time.AsClock();
  ProgressWatch watch(clock);
  watch.Look(Backlog::kPending, Bytes(100));
  time.Advance(kSilence);
  watch.Look(Backlog::kPending, Bytes(100));
  EXPECT_FALSE(watch.IsLong());
  time.Advance(std::chrono::milliseconds(1));
  watch.Look(Backlog::kPending, Bytes(100));
  EXPECT_TRUE(watch.IsLong());
}

// A send that moves is not stuck, however long it takes. A byte leaves
// every 4 s, for 12 s.
TEST(ProgressWatchTest, BytesThatLeaveStartTheTimeOver) {
  ManualClock time;
  const Clock clock = time.AsClock();
  ProgressWatch watch(clock);
  watch.Look(Backlog::kPending, Bytes(0));
  for (std::uint64_t written = 1; written <= 3; ++written) {
    time.Advance(std::chrono::seconds(4));
    watch.Look(Backlog::kPending, Bytes(written));
    EXPECT_FALSE(watch.IsLong()) << "after " << written << " bytes";
  }
}

// With nothing due, no time counts, however long nothing is written.
TEST(ProgressWatchTest, NothingDueIsNeverLong) {
  ManualClock time;
  const Clock clock = time.AsClock();
  ProgressWatch watch(clock);
  watch.Look(Backlog::kEmpty, Bytes(100));
  time.Advance(std::chrono::seconds(60));
  watch.Look(Backlog::kEmpty, Bytes(100));
  EXPECT_FALSE(watch.IsLong());
}

// The time without progress starts at the first look that finds something
// due, not before it. The watcher looks 60 s late, and finds a send due. It
// does not hold the send stuck for those 60 s.
TEST(ProgressWatchTest, TheTimeCountsFromTheFirstLookThatFindsSomethingDue) {
  ManualClock time;
  const Clock clock = time.AsClock();
  ProgressWatch watch(clock);
  watch.Look(Backlog::kEmpty, Bytes(100));
  time.Advance(std::chrono::seconds(60));
  watch.Look(Backlog::kPending, Bytes(100));
  EXPECT_FALSE(watch.IsLong());
  time.Advance(std::chrono::seconds(6));
  watch.Look(Backlog::kPending, Bytes(100));
  EXPECT_TRUE(watch.IsLong());
}

}  // namespace
}  // namespace umbra::network::protocol
