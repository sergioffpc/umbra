// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a cancel is confirmed
// (include/umbra/coordinator/cancel_confirmation.h): a first Ctrl-C only
// asks, a second within 5 s cancels, one after them asks again, and once a
// run suspends or cancels no signal changes how.
//
// The rule alone first: RunControl takes the signals as their handler
// does, and CancelConfirmation looks at them at times the test steps by
// hand. Off a terminal, as here, the prompt is one log line. Then the
// coordinator's own confirmation, against a render node the test plays by
// hand over an InMemoryNetwork (tests/coordinator/fake_render_node.h): a
// first interrupt leaves the render going, a second cancels it, and an
// interrupt during a suspend leaves it a suspend, which says how to
// resume. The coordinator logs to stderr, which those tests point at a file
// in memory, so that they can wait for a line before they go on.

#include "umbra/coordinator/cancel_confirmation.h"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/render/checkpoint.h"

namespace umbra::coordinator {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::coordinator::scripted::Passes;
using ::umbra::delegate::StageRender;
using ::umbra::render::RunControl;
using ::umbra::render::RunStop;
using ::umbra::render::SignalTaken;
using ::umbra::render::StopSignal;
using TimePoint = std::chrono::steady_clock::time_point;

// The prompt of a cancel pending with 5 s to go, as off a terminal.
constexpr std::string_view kPrompt = "Ctrl-C again within 5 s to cancel";

// The times at which `text` occurs in `logged`.
std::size_t Occurrences(const std::string& logged, std::string_view text) {
  std::size_t count = 0;
  for (std::size_t at = logged.find(text); at != std::string::npos;
       at = logged.find(text, at + text.size())) {
    ++count;
  }
  return count;
}

// The prompt counts down the seconds left, rounded up, and never says 0.
TEST(CancelPromptTest, CountsTheSecondsLeftUp) {
  EXPECT_EQ(CancelPrompt(seconds(5)), kPrompt);
  EXPECT_EQ(CancelPrompt(milliseconds(2100)),
            "Ctrl-C again within 3 s to cancel");
  EXPECT_EQ(CancelPrompt(milliseconds(3000)),
            "Ctrl-C again within 3 s to cancel");
  EXPECT_EQ(CancelPrompt(milliseconds(0)), "Ctrl-C again within 1 s to cancel");
}

// One interrupt cancels nothing: the cancel is pending for 5 s of the
// clock, and the prompt is logged once, however often the coordinator
// looks.
TEST(CancelConfirmationTest, AFirstInterruptOnlyAsks) {
  RunControl control;
  const TimePoint start;
  testing::internal::CaptureStderr();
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
  EXPECT_EQ(Occurrences(testing::internal::GetCapturedStderr(), kPrompt), 1U);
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

// Two interrupts between two looks confirm each other.
TEST(CancelConfirmationTest, TwoInterruptsAtOnceCancel) {
  RunControl control;
  CancelConfirmation confirmation;
  control.Signal(StopSignal::kInterrupt);
  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(confirmation.Look(control, TimePoint()), CancelState::kCancelled);
  EXPECT_EQ(control.requested(), RunStop::kCancel);
}

// After 5 s with no second interrupt, the cancel lapses, and the next
// interrupt asks again, for 5 s of its own; the prompt is logged again.
TEST(CancelConfirmationTest, ASecondInterruptAfterFiveSecondsAsksAgain) {
  RunControl control;
  const TimePoint start;
  testing::internal::CaptureStderr();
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
  EXPECT_EQ(Occurrences(testing::internal::GetCapturedStderr(), kPrompt), 2U);
}

// The deadline comes first: a second interrupt the coordinator sees only
// once the 5 s have passed asks again rather than cancels.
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

// Once the run suspends, an interrupt or another suspend changes nothing:
// a suspend never becomes a cancel, and a pending cancel goes.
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

// Points stderr at a file in memory from its construction to its
// destruction, so that what the coordinator logs can be read as it runs.
class StderrFile {
 public:
  StderrFile()
      : file_(memfd_create("umbra_cancel_test", MFD_CLOEXEC)),
        saved_(dup(STDERR_FILENO)) {
    static_cast<void>(std::fflush(stderr));
    if (file_ >= 0) {
      dup2(file_, STDERR_FILENO);
    }
  }
  StderrFile(const StderrFile&) = delete;
  StderrFile& operator=(const StderrFile&) = delete;
  StderrFile(StderrFile&&) = delete;
  StderrFile& operator=(StderrFile&&) = delete;
  // Points stderr back where it was, and frees the file.
  ~StderrFile() {
    static_cast<void>(std::fflush(stderr));
    dup2(saved_, STDERR_FILENO);
    close(saved_);
    close(file_);
  }

  // Everything written to stderr since the construction.
  [[nodiscard]] std::string Text() const {
    std::string text;
    std::array<char, 4096> chunk{};
    std::int64_t offset = 0;
    for (;;) {
      const auto read = pread(file_, chunk.data(), chunk.size(), offset);
      if (read <= 0) {
        return text;
      }
      text.append(chunk.data(), static_cast<std::size_t>(read));
      offset += read;
    }
  }

  // Whether `text` is written within the test's patience, looking again
  // every few milliseconds until it is.
  [[nodiscard]] bool HasWritten(std::string_view text) const {
    const auto end = std::chrono::steady_clock::now() + scripted::kPatience;
    while (!Text().contains(text)) {
      if (std::chrono::steady_clock::now() > end) {
        return false;
      }
      std::this_thread::sleep_for(milliseconds(5));
    }
    return true;
  }

 private:
  // The file stderr points at; negative if it could not be made.
  int file_;
  // A copy of the descriptor stderr pointed at before, to point it back.
  int saved_;
};

class CancelConfirmationRunTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// What has a run checkpoint into `directory`, where a stale checkpoint
// lies, its stops asked by `control`.
scripted::Configure CheckpointedBy(RunControl& control,
                                   const std::filesystem::path& directory) {
  std::ofstream(directory / "checkpoint") << "an earlier checkpoint";
  return [&control, directory](RunRequest& request) {
    request.checkpoints = RunCheckpoints{
        .path = (directory / "checkpoint").string(),
        .interval = std::chrono::hours(1),
        .version = "test",
        .commit = "test",
        .start = RunStart::kNew,
    };
    request.control = &control;
  };
}

// A first interrupt leaves the render going, its prompt logged; a second
// cancels it: the render node is told the run ended, and the checkpoint
// is deleted.
TEST_F(CancelConfirmationRunTest, TheCoordinatorCancelsOnTheSecondInterrupt) {
  auto stage = StageRender::Open(scripted::StageOf(64));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  RunControl control;
  const StderrFile logged;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     CheckpointedBy(control, directory));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  control.Signal(StopSignal::kInterrupt);
  ASSERT_TRUE(logged.HasWritten(kPrompt)) << logged.Text();
  node.SendFilm(0, 0, 1);
  const Passes after = node.Ask(0);
  EXPECT_LT(after.first, after.second);

  control.Signal(StopSignal::kInterrupt);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kCancel);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
}

// An interrupt during a suspend changes nothing: the run is suspended, its
// checkpoint written, and the last line says that the same command
// resumes it.
TEST_F(CancelConfirmationRunTest, AnInterruptDuringASuspendLeavesASuspend) {
  auto stage = StageRender::Open(scripted::StageOf(64));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  RunControl control;
  const StderrFile logged;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     CheckpointedBy(control, directory));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  EXPECT_EQ(control.Signal(StopSignal::kSuspend), SignalTaken::kSuspending);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  EXPECT_EQ(control.Signal(StopSignal::kInterrupt), SignalTaken::kIgnored);
  node.SendFilm(0, 0, 1);
  node.Leave("the coordinator asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, RunStop::kSuspend);
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
  EXPECT_TRUE(logged.Text().contains(
      "; running the same command again resumes the run"))
      << logged.Text();
  EXPECT_FALSE(logged.Text().contains(kPrompt)) << logged.Text();
}

}  // namespace
}  // namespace umbra::coordinator
