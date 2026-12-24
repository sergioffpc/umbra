// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how the coordinator node confirms a cancel
// (include/umbra/coordinator/run/cancel_confirmation.h).
//
// A cancel deletes the run's checkpoint, and with it perhaps hours of render. A
// user may press Ctrl-C by mistake. So one Ctrl-C cancels nothing. The rule has
// three parts:
//
// 1. A first Ctrl-C only asks. A second Ctrl-C within 5 s cancels the run.
// 2. A Ctrl-C after those 5 s asks again.
// 3. Once a run suspends or cancels, no signal changes how it stops.
//
// The first tests check the rule alone. They give RunControl the signals, as
// umbra's signal handler does. They call CancelConfirmation::Look with instants
// of their own choice, so no test waits 5 s. They record every prompt it shows.
//
// The later tests check that a real coordinator node follows the rule. The test
// plays a render node by hand (tests/coordinator/run/fake_render_node.h). They
// show three cases:
//
// a. A first interrupt leaves the render going.
// b. A second interrupt cancels the render.
// c. An interrupt during a suspend leaves it a suspend, and the log says how to
//    resume.
//
// These tests also record the prompts and the log. So the test can wait for the
// prompt before it sends the second interrupt.

#include "umbra/coordinator/run/cancel_confirmation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::coordinator::checkpoint::RunControl;
using ::umbra::coordinator::checkpoint::RunStop;
using ::umbra::coordinator::checkpoint::SignalTaken;
using ::umbra::coordinator::checkpoint::StopSignal;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;
// An instant of the clock that CancelConfirmation reads.
using TimePoint = std::chrono::steady_clock::time_point;

// The prompt of a pending cancel with 5 s to go.
constexpr std::string_view kPrompt = "Ctrl-C again within 5 s to cancel";

// Counts how often `notice` appears among `notices`.
std::size_t Occurrences(const std::vector<std::string>& notices,
                        std::string_view notice) {
  return static_cast<std::size_t>(std::ranges::count(notices, notice));
}

// The prompt gives the seconds left, rounded up, and never says 0. With 2.1 s
// left it says 3 s, and with none left it says 1 s.
TEST(CancelPromptTest, CountsTheSecondsLeftUp) {
  EXPECT_EQ(CancelPrompt(seconds(5)), kPrompt);
  EXPECT_EQ(CancelPrompt(milliseconds(2100)),
            "Ctrl-C again within 3 s to cancel");
  EXPECT_EQ(CancelPrompt(milliseconds(3000)),
            "Ctrl-C again within 3 s to cancel");
  EXPECT_EQ(CancelPrompt(milliseconds(0)), "Ctrl-C again within 1 s to cancel");
}

// One interrupt cancels nothing. The cancel is pending for 5 s of the clock,
// and the progress notice shows its prompt. The coordinator node looks three
// times, and the prompt has 5 s, then 4 s, then 1 s to go. Once the
// confirmation is destroyed, the notice is empty again.
TEST(CancelConfirmationTest, AFirstInterruptOnlyAsks) {
  RunControl control;
  const TimePoint start;
  const base::diagnostic::testing::ProgressCapture shown;
  {
    CancelConfirmation confirmation;
    EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kCounted);
    EXPECT_EQ(control.requested(), RunStop::kNone);
    EXPECT_EQ(confirmation.Look(control, start), CancelState::kPending);
    EXPECT_EQ(confirmation.Look(control, start + seconds(1)),
              CancelState::kPending);
    EXPECT_EQ(confirmation.Look(control, start + milliseconds(4999)),
              CancelState::kPending);
    EXPECT_EQ(control.requested(), RunStop::kNone);
  }
  EXPECT_EQ(shown.Notices(),
            (std::vector<std::string>{
                std::string(kPrompt), "Ctrl-C again within 4 s to cancel",
                "Ctrl-C again within 1 s to cancel", ""}));
}

// A second interrupt within 5 s of the first cancels the run.
TEST(CancelConfirmationTest, ASecondInterruptWithinFiveSecondsCancels) {
  RunControl control;
  CancelConfirmation confirmation;
  const TimePoint start;
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, start), CancelState::kPending);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kCounted);
  EXPECT_EQ(confirmation.Look(control, start + milliseconds(4999)),
            CancelState::kCancelled);
  EXPECT_EQ(control.requested(), RunStop::kCancel);
}

// Two interrupts between two looks of the coordinator node confirm each other.
// The first look already finds the run cancelled.
TEST(CancelConfirmationTest, TwoInterruptsAtOnceCancel) {
  RunControl control;
  CancelConfirmation confirmation;
  control.Signal(StopSignal::kInterrupt);
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, TimePoint()), CancelState::kCancelled);
  EXPECT_EQ(control.requested(), RunStop::kCancel);
}

// A cancel lapses after 5 s with no second interrupt. The next interrupt
// asks again, for 5 s of its own, and the prompt is set again.
TEST(CancelConfirmationTest, ASecondInterruptAfterFiveSecondsAsksAgain) {
  RunControl control;
  const TimePoint start;
  const base::diagnostic::testing::ProgressCapture shown;
  {
    CancelConfirmation confirmation;
    control.Signal(StopSignal::kInterrupt);
    EXPECT_EQ(confirmation.Look(control, start), CancelState::kPending);
    EXPECT_EQ(confirmation.Look(control, start + seconds(5)),
              CancelState::kNone);
    control.Signal(StopSignal::kInterrupt);
    EXPECT_EQ(confirmation.Look(control, start + seconds(6)),
              CancelState::kPending);
    EXPECT_EQ(control.requested(), RunStop::kNone);
    EXPECT_EQ(confirmation.Look(control, start + milliseconds(10999)),
              CancelState::kPending);
    EXPECT_EQ(confirmation.Look(control, start + seconds(11)),
              CancelState::kNone);
  }
  EXPECT_EQ(Occurrences(shown.Notices(), kPrompt), 2U);
}

// The deadline comes before the interrupts. The coordinator node may see a
// second interrupt only after the 5 s have passed. That interrupt asks again,
// and does not cancel.
TEST(CancelConfirmationTest, AnInterruptSeenAfterTheDeadlineAsksAgain) {
  RunControl control;
  CancelConfirmation confirmation;
  const TimePoint start;
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, start), CancelState::kPending);
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, start + seconds(5)),
            CancelState::kPending);
  EXPECT_EQ(control.requested(), RunStop::kNone);
}

// Once the run suspends, an interrupt or another suspend changes nothing.
// A suspend never becomes a cancel, and a pending cancel is dropped.
TEST(CancelConfirmationTest, ASuspendIsNeverCancelled) {
  RunControl control;
  CancelConfirmation confirmation;
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, TimePoint()), CancelState::kPending);
  EXPECT_EQ(control.Signal(StopSignal::kSuspend), SignalTaken::kSuspending);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  EXPECT_EQ(control.Signal(StopSignal::kSuspend), SignalTaken::kIgnored);
  EXPECT_EQ(confirmation.Look(control, TimePoint() + seconds(1)),
            CancelState::kNone);
  EXPECT_EQ(control.requested(), RunStop::kSuspend);
}

// Once the run cancels, a suspend or an interrupt changes nothing.
TEST(CancelConfirmationTest, ACancelIsNeverSuspended) {
  RunControl control;
  CancelConfirmation confirmation;
  control.Signal(StopSignal::kInterrupt);
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, TimePoint()), CancelState::kCancelled);
  EXPECT_EQ(control.Signal(StopSignal::kSuspend), SignalTaken::kIgnored);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  EXPECT_EQ(confirmation.Look(control, TimePoint() + seconds(1)),
            CancelState::kCancelled);
  EXPECT_EQ(control.requested(), RunStop::kCancel);
}

// The events of the phases whose name begins with "Rendering", in order.
std::vector<base::diagnostic::testing::ProgressEvent> RenderingEvents(
    const base::diagnostic::testing::ProgressCapture& shown) {
  std::vector<base::diagnostic::testing::ProgressEvent> rendering;
  for (base::diagnostic::testing::ProgressEvent& event : shown.Events()) {
    if (event.text.starts_with("Rendering")) {
      rendering.push_back(std::move(event));
    }
  }
  return rendering;
}

// Expects the "Rendering" line of `shown` to end as stopped for `why`, and
// never as failed.
void ExpectRenderingStopped(
    const base::diagnostic::testing::ProgressCapture& shown,
    base::diagnostic::PhaseStop why) {
  using Kind = base::diagnostic::testing::ProgressEvent::Kind;
  const auto rendering = RenderingEvents(shown);
  ASSERT_FALSE(rendering.empty());
  EXPECT_EQ(rendering.back().kind, Kind::kStopped);
  EXPECT_EQ(rendering.back().stop, why);
  EXPECT_FALSE(std::ranges::any_of(rendering, [](const auto& event) {
    return event.kind == Kind::kFailed;
  }));
}

// The tests of a coordinator node that takes interrupts. The suite initializes
// StageRender once, before its first test.
class CancelConfirmationRunTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Configures a run to write its checkpoint into `directory`, and to take
// its stops from `control`. The function first writes a stale checkpoint
// there.
scripted::Configure CheckpointedBy(RunControl& control,
                                   const std::filesystem::path& directory) {
  std::ofstream(directory / "checkpoint") << "an earlier checkpoint";
  return [&control, directory](RunRequest& request) {
    request.checkpoints = RunCheckpoints{
        .path = (directory / "checkpoint").string(),
        .interval = std::chrono::hours(1),
        .build = {.version = "test", .commit = "test"},
        .start = RunStart::kNew,
    };
    request.control = &control;
  };
}

// A first interrupt leaves the render going, and the prompt is noticed. A
// second interrupt cancels the render. The coordinator node tells the render
// node that the run ended, and deletes the checkpoint. The frame's line ends
// as cancelled, not failed.
TEST_F(CancelConfirmationRunTest,
       TheCoordinatorNodeCancelsOnTheSecondInterrupt) {
  auto stage = StageRender::Open(scripted::StageOf(64));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  RunControl control;
  const base::diagnostic::testing::ProgressCapture shown;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         CheckpointedBy(control, directory));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  control.Signal(StopSignal::kInterrupt);
  ASSERT_TRUE(shown.HasNoticedWithin(kPrompt, scripted::kPatience));
  node.SendFilm(0, 0, 1);
  const Passes after = node.Ask(0);
  EXPECT_LT(after.first, after.second);

  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kCancel);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
  ExpectRenderingStopped(shown, base::diagnostic::PhaseStop::kCancelled);
}

// An interrupt during a suspend changes nothing. The run suspends and writes
// its checkpoint. The frame's line ends as suspended, not failed. No prompt
// shows, and the log says that the same command resumes the run.
TEST_F(CancelConfirmationRunTest, AnInterruptDuringASuspendLeavesASuspend) {
  auto stage = StageRender::Open(scripted::StageOf(64));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  RunControl control;
  const base::diagnostic::testing::LogCapture logged;
  const base::diagnostic::testing::ProgressCapture shown;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         CheckpointedBy(control, directory));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  EXPECT_EQ(control.Signal(StopSignal::kSuspend), SignalTaken::kSuspending);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  node.SendFilm(0, 0, 1);
  node.Leave("the coordinator node asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kSuspend);
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
  EXPECT_TRUE(logged.Text().contains(
      "; running the same command again resumes the run"))
      << logged.Text();
  EXPECT_EQ(Occurrences(shown.Notices(), kPrompt), 0U);
  ExpectRenderingStopped(shown, base::diagnostic::PhaseStop::kSuspended);
}

}  // namespace
}  // namespace umbra::coordinator::run
