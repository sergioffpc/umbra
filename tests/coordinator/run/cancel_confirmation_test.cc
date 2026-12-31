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
//
// The last tests interrupt a coordinator node that still prepares its run,
// before any frame. HeldPreparation holds it there for as long as the test
// needs. The tests step the coordinator node's clock by hand, so none waits
// for real time to pass.

#include "umbra/coordinator/run/cancel_confirmation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <latch>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/diagnostic/log.h"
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
  std::ofstream(directory / "checkpoint.0001") << "an earlier checkpoint";
  return [&control, directory](RunRequest& request) {
    request.directory = directory.string();
    request.checkpoints = RunCheckpoints{
        .interval = std::chrono::hours(1),
        .build = {.version = "test", .commit = "test"},
        .start = RunStart::kNew,
    };
    request.control = &control;
  };
}

// A first interrupt leaves the render going, and the prompt is noticed. A
// second interrupt cancels the render. The coordinator node tells the render
// node that the run ended, and leaves the checkpoint. The frame's line ends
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
  EXPECT_EQ(node.Ask(0), (Passes{0, 64}));

  control.Signal(StopSignal::kInterrupt);
  ASSERT_TRUE(shown.HasNoticedWithin(kPrompt, scripted::kPatience));
  // The render goes on: the partial film folds, and the next one is granted.
  node.SendFilm(0, 0, 1);
  node.SendFilm(0, 1, 2);

  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kCancel);
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint.0001"));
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
  EXPECT_EQ(node.Ask(0), (Passes{0, 64}));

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
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint.0001"));
  EXPECT_TRUE(logged.Text().contains(
      "; running the same command again resumes the run"))
      << logged.Text();
  EXPECT_EQ(Occurrences(shown.Notices(), kPrompt), 0U);
  ExpectRenderingStopped(shown, base::diagnostic::PhaseStop::kSuspended);
}

// Holds up the coordinator node as it prepares a run, until Release. It is the
// log's sink. Once the coordinator node has read the stage, it logs how much
// memory it reserved for the films. This sink returns from that message only
// after Release, so the coordinator node's thread waits there. A stage that
// takes long to open holds the same thread at the step before.
class HeldPreparation final : public base::diagnostic::LogSink {
 public:
  HeldPreparation() { base::diagnostic::SetLogSink(this); }
  HeldPreparation(const HeldPreparation&) = delete;
  HeldPreparation& operator=(const HeldPreparation&) = delete;
  HeldPreparation(HeldPreparation&&) = delete;
  HeldPreparation& operator=(HeldPreparation&&) = delete;
  ~HeldPreparation() override { base::diagnostic::SetLogSink(nullptr); }

  void Write(base::diagnostic::LogLevel /*level*/,
             base::diagnostic::LogComponent /*component*/,
             std::string_view message,
             base::diagnostic::LogOrigin /*origin*/) override {
    if (message.starts_with("Reserved ")) {
      released_.wait();
    }
  }

  // Lets the coordinator node go on. The test calls it once.
  void Release() { released_.count_down(); }

 private:
  std::latch released_{1};
};

// Configures a run to take its stops from `control`.
scripted::Configure StoppedBy(RunControl& control) {
  return [&control](RunRequest& request) { request.control = &control; };
}

// Waits at most kPatience until `shown` has recorded `notices`, and no others.
// Returns whether it has.
bool HasRecorded(const base::diagnostic::testing::ProgressCapture& shown,
                 const std::vector<std::string>& notices) {
  const auto start = std::chrono::steady_clock::now();
  while (shown.Notices() != notices) {
    if (std::chrono::steady_clock::now() - start > scripted::kPatience) {
      return false;
    }
    std::this_thread::sleep_for(milliseconds(1));
  }
  return true;
}

// The prompt shows while the coordinator node still prepares the run, and goes
// away after 5 s. An interrupt that comes 6 s after the first asks again, and
// cancels nothing. That second one is still pending as the frame begins, so a
// third within 5 s of it cancels the run. No render node joins, so none
// commits the frame, and its "Rendering" line never begins.
TEST_F(CancelConfirmationRunTest,
       InterruptsFarApartBeforeTheFirstFrameOnlyAsk) {
  RunControl control;
  HeldPreparation held;
  const base::diagnostic::testing::ProgressCapture shown;
  const std::string prompt(kPrompt);
  CoordinatorNodeRun run(64, 1, Cluster::kYes, StoppedBy(control));

  control.Signal(StopSignal::kInterrupt);
  EXPECT_TRUE(HasRecorded(shown, {prompt}));
  run.clock().Advance(seconds(6));
  EXPECT_TRUE(HasRecorded(shown, {prompt, ""}));
  control.Signal(StopSignal::kInterrupt);
  EXPECT_TRUE(HasRecorded(shown, {prompt, "", prompt}));
  EXPECT_EQ(control.requested(), RunStop::kNone);
  EXPECT_TRUE(RenderingEvents(shown).empty());

  held.Release();
  EXPECT_FALSE(run.EndsWithin(milliseconds(200)));
  EXPECT_TRUE(RenderingEvents(shown).empty());
  EXPECT_EQ(control.requested(), RunStop::kNone);
  control.Signal(StopSignal::kInterrupt);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kCancel);
}

// A second interrupt within 5 s of the first cancels the run while the
// coordinator node still prepares it. The run ends once it is prepared.
TEST_F(CancelConfirmationRunTest,
       TwoInterruptsWithinFiveSecondsBeforeTheFirstFrameCancel) {
  RunControl control;
  HeldPreparation held;
  const base::diagnostic::testing::ProgressCapture shown;
  CoordinatorNodeRun run(64, 1, Cluster::kYes, StoppedBy(control));

  control.Signal(StopSignal::kInterrupt);
  EXPECT_TRUE(shown.HasNoticedWithin(kPrompt, scripted::kPatience));
  run.clock().Advance(milliseconds(4999));
  control.Signal(StopSignal::kInterrupt);
  EXPECT_TRUE(shown.HasNoticedWithin("", scripted::kPatience));
  EXPECT_EQ(control.requested(), RunStop::kCancel);
  EXPECT_TRUE(RenderingEvents(shown).empty());

  held.Release();
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kCancel);
}

}  // namespace
}  // namespace umbra::coordinator::run
