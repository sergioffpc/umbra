// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how the coordinator node times the wait for a render node that it
// hears, and that sends no part of what the run waits for
// (src/coordinator/run/hang_watch.h). The test gives the watch its times by
// hand. It checks that:
//
// - Up to 5 s without a part, a part is awaited.
// - After more than 5 s, the watch says once that the render node is slow.
// - After more than 15 s, the watch holds that the render node hangs.
// - A part starts the wait anew, and the warning with it.

#include "hang_watch.h"

#include <gtest/gtest.h>

#include <chrono>

namespace umbra::coordinator::run {
namespace {

using std::chrono::seconds;
using Verdict = HangWatch::Verdict;

// A time `after` the start of the test's clock.
std::chrono::steady_clock::time_point At(seconds after) {
  return std::chrono::steady_clock::time_point(after);
}

// The wait starts at 100 s. At 105 s, which is 5 s later, a part is still
// awaited: the warning comes after more than 5 s.
TEST(HangWatchTest, APartIsAwaitedForFiveSeconds) {
  HangWatch watch;
  watch.Restart(At(seconds(100)));

  EXPECT_EQ(watch.Judge(At(seconds(100))), Verdict::kAwaited);
  EXPECT_EQ(watch.Judge(At(seconds(105))), Verdict::kAwaited);
  EXPECT_EQ(watch.Still(At(seconds(105))), seconds(5));
}

// At 106 s the render node is slow. The watch says so once: at 107 s it
// awaits a part again, so its caller warns once.
TEST(HangWatchTest, SaysOnceThatTheRenderNodeIsSlow) {
  HangWatch watch;
  watch.Restart(At(seconds(100)));

  EXPECT_EQ(watch.Judge(At(seconds(106))), Verdict::kSlow);
  EXPECT_EQ(watch.Judge(At(seconds(107))), Verdict::kAwaited);
}

// At 115 s, which is 15 s after the start, the render node does not hang
// yet. At 116 s it does, and it still does at 117 s.
TEST(HangWatchTest, HoldsThatTheRenderNodeHangsAfterFifteenSeconds) {
  HangWatch watch;
  watch.Restart(At(seconds(100)));
  EXPECT_EQ(watch.Judge(At(seconds(106))), Verdict::kSlow);

  EXPECT_EQ(watch.Judge(At(seconds(115))), Verdict::kAwaited);
  EXPECT_EQ(watch.Judge(At(seconds(116))), Verdict::kHung);
  EXPECT_EQ(watch.Judge(At(seconds(117))), Verdict::kHung);
}

// A render node that was never warned of hangs all the same, once more than
// 15 s have passed.
TEST(HangWatchTest, HangsWithoutAWarningFirst) {
  HangWatch watch;
  watch.Restart(At(seconds(100)));

  EXPECT_EQ(watch.Judge(At(seconds(120))), Verdict::kHung);
}

// The watch warned at 106 s. A part comes at 110 s, and starts the wait
// anew: at 116 s the render node is slow again, and at 125 s it does not hang
// yet.
TEST(HangWatchTest, APartStartsTheWaitAndTheWarningAnew) {
  HangWatch watch;
  watch.Restart(At(seconds(100)));
  EXPECT_EQ(watch.Judge(At(seconds(106))), Verdict::kSlow);

  watch.Restart(At(seconds(110)));

  EXPECT_EQ(watch.Judge(At(seconds(115))), Verdict::kAwaited);
  EXPECT_EQ(watch.Judge(At(seconds(116))), Verdict::kSlow);
  EXPECT_EQ(watch.Judge(At(seconds(125))), Verdict::kAwaited);
  EXPECT_EQ(watch.Judge(At(seconds(126))), Verdict::kHung);
}

}  // namespace
}  // namespace umbra::coordinator::run
