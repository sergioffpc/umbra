// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what a phase reports, and the one time it measures
// (docs/adr/0023-phases-are-timed-and-reported.md). The tests check these
// properties:
//
// - A phase tells the installed sink when it begins and how it ends. A
//   finished phase reports its time and sizes, and returns the same time
//   to its caller. A stopped phase reports why it stopped, and does not
//   fail.
// - A phase that runs beside the one shown begins only once ShowLine is
//   called.
// - A phase that writes no line, and any phase while no sink is installed,
//   reports nothing and is timed all the same.
//
// How a phase looks on stderr belongs to the app
// (tests/umbra/progress_output_test.cc).

#include "umbra/base/diagnostic/progress.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "diagnostics_capture.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::diagnostic {
namespace {

using std::chrono::milliseconds;
using ::umbra::base::diagnostic::testing::ProgressCapture;
using ::umbra::base::diagnostic::testing::ProgressEvent;
using Kind = ::umbra::base::diagnostic::testing::ProgressEvent::Kind;
using Clock = std::chrono::steady_clock;

// A finished phase reports to the sink the same time that Finish returns.
// The phase begins as it is constructed, counts 7 of 12 prims, and
// finishes with two sizes. The sink sees the name at the start. At the end
// it sees the time, the work done and the sizes. Work() is then the total,
// 12, whatever Add counted.
TEST(ProgressPhaseTest, ReportsItsBeginningAndItsFinishWithItsTime) {
  const ProgressCapture capture;
  std::chrono::duration<double> time{};
  {
    ProgressPhase phase("Syncing scene", "prims", 12);
    phase.Add(7);
    EXPECT_EQ(phase.Done(), 7U);
    EXPECT_EQ(phase.Total(), 12U);
    std::this_thread::sleep_for(milliseconds{20});
    time = phase.Finish({{.value = std::uint64_t{1204}, .noun = "prims"},
                         {.value = quantity::Bytes(33135820), .noun = ""}});
    EXPECT_EQ(phase.Work(), 12U);
  }

  const std::vector<ProgressEvent> events = capture.Events();
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events[0].kind, Kind::kBegan);
  EXPECT_EQ(events[0].text, "Syncing scene");
  EXPECT_EQ(events[1].kind, Kind::kFinished);
  EXPECT_EQ(events[1].text, "Syncing scene");
  EXPECT_EQ(events[1].time, time);
  EXPECT_EQ(events[1].done, 7U);
  EXPECT_EQ(events[1].sizes,
            (std::vector<std::string>{"1204 prims", "31.6 MiB "}));
  EXPECT_GE(time, milliseconds{20});
}

// A phase left without Finish fails as it is destroyed, at the work done
// so far. That happens on an error. The first phase is destroyed after 1
// of 3 layers, and fails. The second fails by hand. A later Finish
// reports nothing more, and returns zero, the time of a failed phase.
TEST(ProgressPhaseTest, FailsWhenDestroyedUnfinished) {
  const ProgressCapture capture;
  {
    ProgressPhase phase("Loading stage", "layers", 3);
    phase.Add(1);
  }
  ProgressPhase failed("Writing a.exr", "files", 1);
  failed.Fail();
  EXPECT_EQ(failed.Finish(), std::chrono::duration<double>{});

  const std::vector<ProgressEvent> events = capture.Events();
  ASSERT_EQ(events.size(), 4U);
  EXPECT_EQ(events[1].kind, Kind::kFailed);
  EXPECT_EQ(events[1].text, "Loading stage");
  EXPECT_EQ(events[1].done, 1U);
  EXPECT_EQ(events[3].kind, Kind::kFailed);
  EXPECT_EQ(events[3].text, "Writing a.exr");
}

// A phase stopped by hand reports why, at the work done so far, and does
// not fail. The phase stops after 31 of 256 spp, as a cancelled render
// does. Its destructor reports nothing more, nor does a later Fail.
TEST(ProgressPhaseTest, StopsWithoutFailing) {
  const ProgressCapture capture;
  {
    ProgressPhase phase("Rendering a.exr", "spp", 256);
    phase.Add(31);
    phase.Stop(PhaseStop::kCancelled);
    phase.Fail();
  }
  ProgressPhase suspended("Rendering b.exr", "spp", 256);
  suspended.Stop(PhaseStop::kSuspended);

  const std::vector<ProgressEvent> events = capture.Events();
  ASSERT_EQ(events.size(), 4U);
  EXPECT_EQ(events[1].kind, Kind::kStopped);
  EXPECT_EQ(events[1].text, "Rendering a.exr");
  EXPECT_EQ(events[1].done, 31U);
  EXPECT_EQ(events[1].stop, PhaseStop::kCancelled);
  EXPECT_EQ(events[3].kind, Kind::kStopped);
  EXPECT_EQ(events[3].stop, PhaseStop::kSuspended);
}

// A phase of ProgressLine::kLater begins only at ShowLine, yet its time
// runs from its construction. Two images render side by side, a phase each.
// The second phase counts 5 samples per pixel (spp) before ShowLine, and the
// sink sees those 5 as the phase begins. A second ShowLine does nothing. A
// third phase that ends before ShowLine reports only its end.
TEST(ProgressPhaseTest, ALaterPhaseBeginsAtShowLine) {
  const ProgressCapture capture;
  const auto before = Clock::now();
  ProgressPhase first("Rendering a.exr", "spp", 4);
  ProgressPhase second("Rendering b.exr", "spp", 10, ProgressRate::kHidden,
                       ProgressLine::kLater);
  second.Add(5);
  std::this_thread::sleep_for(milliseconds{50});
  static_cast<void>(first.Finish());
  second.ShowLine();
  second.ShowLine();
  const auto time = second.Finish();
  {
    ProgressPhase unseen("Rendering c.exr", "spp", 1, ProgressRate::kHidden,
                         ProgressLine::kLater);
    static_cast<void>(unseen.Finish());
  }

  const std::vector<ProgressEvent> events = capture.Events();
  ASSERT_EQ(events.size(), 5U);
  EXPECT_EQ(events[0].text, "Rendering a.exr");
  EXPECT_EQ(events[1].kind, Kind::kFinished);
  EXPECT_EQ(events[2].kind, Kind::kBegan);
  EXPECT_EQ(events[2].text, "Rendering b.exr");
  EXPECT_EQ(events[2].done, 5U);
  EXPECT_EQ(events[3].kind, Kind::kFinished);
  EXPECT_EQ(events[4].kind, Kind::kFinished);
  EXPECT_EQ(events[4].text, "Rendering c.exr");
  EXPECT_GE(time, milliseconds{50});
  EXPECT_LE(time, Clock::now() - before);
}

// FinishAt measures the time up to the end it is given, not up to the
// call. The work ends 120 ms after the start, and the owner calls FinishAt
// at 300 ms. The time is between 100 and 120 ms. A later Finish returns
// that same time and reports nothing.
TEST(ProgressPhaseTest, FinishAtReportsTheTimeTheWorkEnded) {
  const ProgressCapture capture;
  const auto before = Clock::now();
  ProgressPhase phase("Denoising beauty.exr", "pixels", 64);
  std::this_thread::sleep_for(milliseconds{300});
  const auto time = phase.FinishAt(before + milliseconds{120});

  EXPECT_LE(time, milliseconds{120});
  EXPECT_GT(time, milliseconds{100});
  EXPECT_EQ(capture.Events().back().time, time);
  EXPECT_EQ(phase.Finish(), time);
  EXPECT_EQ(capture.Events().size(), 2U);
}

// A silent phase still measures its time. One phase is of
// ProgressLine::kNone, with a sink installed. The other runs while no sink
// is installed. Neither reports, and both measure at least their 20 ms.
TEST(ProgressPhaseTest, IsTimedWithoutReporting) {
  std::chrono::duration<double> quiet{};
  {
    const ProgressCapture capture;
    ProgressPhase merge("Merging", "films", 3, ProgressRate::kHidden,
                        ProgressLine::kNone);
    std::this_thread::sleep_for(milliseconds{20});
    quiet = merge.Finish();
    EXPECT_TRUE(capture.Events().empty());
  }
  ProgressPhase alone("Syncing scene", "prims", 1);
  std::this_thread::sleep_for(milliseconds{20});
  EXPECT_GE(alone.Finish(), milliseconds{20});
  EXPECT_GE(quiet, milliseconds{20});
}

// A notice reaches the sink as it is set and as it is taken away. A notice
// set with no sink installed goes nowhere. Then the sink sees a countdown
// and an empty notice that takes the countdown away.
TEST(ProgressNoticeTest, ReachesTheSink) {
  SetProgressNotice("dropped");
  const ProgressCapture capture;
  SetProgressNotice("Ctrl-C again within 3 s to cancel");
  SetProgressNotice({});

  EXPECT_EQ(capture.Notices(), (std::vector<std::string>{
                                   "Ctrl-C again within 3 s to cancel", ""}));
}

}  // namespace
}  // namespace umbra::base::diagnostic
