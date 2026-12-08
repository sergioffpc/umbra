// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what a phase reports, and the one time it measures
// (docs/adr/0023-phases-are-timed-and-reported.md): a phase tells the sink
// installed when it begins and how it ends, finished with its time and
// sizes or failed, and hands the caller that same time; a phase that runs
// beside the one shown begins only once ShowLine is called; a phase that
// writes no line, or any phase while no sink is installed, reports nothing
// and is timed all the same. How a phase looks on stderr is the app's
// (tests/umbra/progress_output_test.cc).

#include "umbra/core/progress.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "diagnostics_capture.h"

namespace umbra::core {
namespace {

using std::chrono::milliseconds;
using ::umbra::core::testing::ProgressCapture;
using ::umbra::core::testing::ProgressEvent;
using Kind = ::umbra::core::testing::ProgressEvent::Kind;
using Clock = std::chrono::steady_clock;

// A phase begins as it is constructed and ends finished: the sink sees its
// name, and at its end the time Finish hands the caller, the work done
// and the sizes it was given. The work counted from any thread is what
// the sink reads; once finished it is the total, whatever Add counted.
TEST(ProgressPhaseTest, ReportsItsBeginningAndItsFinishWithItsTime) {
  const ProgressCapture capture;
  std::chrono::duration<double> time{};
  {
    ProgressPhase phase("Syncing scene", "prims", 12);
    phase.Add(7);
    EXPECT_EQ(phase.Done(), 7U);
    EXPECT_EQ(phase.Total(), 12U);
    std::this_thread::sleep_for(milliseconds{20});
    time = phase.Finish(
        {{.value = 1204, .noun = "prims"},
         {.value = 33135820, .noun = "", .unit = SizeUnit::kBytes}});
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
            (std::vector<std::string>{"1204 prims", "33135820 "}));
  EXPECT_GE(time, milliseconds{20});
}

// A phase left without Finish, as on an error, fails as it is destroyed,
// at the work done so far; once ended it reports nothing more, and a
// second Finish gives the time it ended with, zero for a failed phase.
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

// Two phases side by side, as the renders of two products whose devices
// overlap them: the second, ProgressLine::kLater, begins only once
// ShowLine is called, with the work it counted meanwhile, though its time
// runs from its construction. One ended before ShowLine reports its end
// alone.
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

// A phase whose work ended on another thread is finished later by its
// owner: FinishAt is given the clock reading taken as the work ended, and
// the phase reports the time from its construction to then, not to the
// call. Asked again, it keeps that time.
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

// A phase too short to show (ProgressLine::kNone), and any phase while no
// sink is installed, report nothing, and are timed all the same.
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

// A notice reaches the sink as it is set and as it is taken away; with no
// sink installed it goes nowhere.
TEST(ProgressNoticeTest, ReachesTheSink) {
  SetProgressNotice("dropped");
  const ProgressCapture capture;
  SetProgressNotice("Ctrl-C again within 3 s to cancel");
  SetProgressNotice({});

  EXPECT_EQ(capture.Notices(), (std::vector<std::string>{
                                   "Ctrl-C again within 3 s to cancel", ""}));
}

}  // namespace
}  // namespace umbra::core
