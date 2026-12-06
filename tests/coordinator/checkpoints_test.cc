// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a coordinator (include/umbra/coordinator/coordinator.h)
// checkpoints, suspends, cancels and resumes its run, against render nodes
// the test plays by hand over an InMemoryNetwork, with a clock the test
// steps (tests/coordinator/fake_render_node.h).
//
// The checkpoint holds what the coordinator folded, read from its own
// film: a periodic one is written with no message to a render node. A
// suspend asks each render node to stop, folds the films they send as
// they leave, writes the checkpoint and ends the run; a cancel ends it at
// once and deletes the checkpoint; the last render node lost without a
// cluster leaves a checkpoint behind. A run resumed from it hands out only
// the passes the checkpoint lacks, so that every pass is folded once, by
// whichever render nodes join it.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/error.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/render/checkpoint.h"
#include "umbra/resume/resume.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::Configure;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::coordinator::scripted::kPatience;
using ::umbra::coordinator::scripted::Passes;
using ::umbra::delegate::StageRender;
using ::umbra::device::PassRanges;

class CheckpointsTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The checkpoints of a run in the directory `directory`, every `interval`,
// starting as `start` says, its stops asked by `control`, if any.
Configure WithCheckpoints(const std::filesystem::path& directory,
                          std::chrono::seconds interval,
                          RunStart start = RunStart::kNew,
                          render::RunControl* control = nullptr) {
  return [=](RunRequest& request) {
    request.checkpoints = RunCheckpoints{
        .path = (directory / "checkpoint").string(),
        .interval = interval,
        .version = "test",
        .commit = "test",
        .start = start,
    };
    request.control = control;
  };
}

// Waits for a file at `path`, up to the test's patience; gives whether
// one came.
bool AwaitFile(const std::filesystem::path& path) {
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < kPatience) {
    if (std::filesystem::exists(path)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// The passes of the product of the one frame of the checkpoint at `path`.
PassRanges PassesIn(const std::filesystem::path& path) {
  const auto stored = resume::ReadCheckpoint(path.string());
  EXPECT_TRUE(stored.has_value()) << stored.error().message();
  if (!stored.has_value() || stored->frames.size() != 1 ||
      stored->frames.front().products.size() != 1) {
    ADD_FAILURE() << "not one frame of one product";
    return {};
  }
  return stored->frames.front().products.front().ranges;
}

TEST_F(CheckpointsTest,
       AnIntervalWritesWhatIsFoldedWithNoMessageToARenderNode) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint";
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     WithCheckpoints(directory, std::chrono::seconds(2)));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  // Answered once the film before has folded: the coordinator reads a
  // render node's messages in order.
  const Passes held = node.Ask(0);

  run.clock().Advance(std::chrono::seconds(3));
  node.Beat(0);
  ASSERT_TRUE(AwaitFile(checkpoint));
  EXPECT_TRUE(node.StaysQuiet());
  EXPECT_EQ(PassesIn(checkpoint), PassRanges({{.first = 0, .end = 1}}));

  // The run completes, and its checkpoint goes.
  node.SendFilm(0, held.first, held.second);
  std::uint32_t folded = held.second;
  while (folded < 8) {
    const Passes block = node.Ask(0);
    node.SendFilm(0, block.first, block.second);
    folded += block.second - block.first;
  }
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kNone);
  EXPECT_GE(figures->checkpoints.written, 1U);
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
}

// Every run writes its checkpoint every kCheckpointInterval, 15 minutes of
// the coordinator's clock, unless its request says otherwise. The render
// node leaves once its film is folded, so that the clock can move on by
// minutes without the coordinator finding it silent; the run, of a
// cluster, waits for another, and goes on taking its checkpoints.
TEST_F(CheckpointsTest, ARunCheckpointsEveryFifteenMinutesByDefault) {
  EXPECT_EQ(kCheckpointInterval, std::chrono::minutes(15));
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint";
  render::RunControl control;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kYes,
                     [&](RunRequest& request) {
                       request.checkpoints = RunCheckpoints{
                           .path = checkpoint.string(),
                           .version = "test",
                           .commit = "test",
                       };
                       request.control = &control;
                     });
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  node.Leave("the test is done with it");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  // A second short of the interval, none is written, however many rounds
  // the coordinator makes.
  run.clock().Advance(kCheckpointInterval - std::chrono::seconds(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
  // At the interval, one is.
  run.clock().Advance(std::chrono::seconds(1));
  ASSERT_TRUE(AwaitFile(checkpoint));

  // The file is read only once the run has ended, its periodic writer
  // joined: the suspend waits for it, then writes the checkpoint once more,
  // of the same passes, since no render node has sent any since.
  control.Request(render::RunStop::kSuspend);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kSuspend);
  // The periodic one and the suspend's: no other.
  EXPECT_EQ(figures->checkpoints.written, 2U);
  EXPECT_EQ(PassesIn(checkpoint), PassRanges({{.first = 0, .end = 1}}));
}

TEST_F(CheckpointsTest,
       ASuspendStopsTheRenderNodesFoldsTheirFilmsAndCheckpoints) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  render::RunControl control;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     WithCheckpoints(directory, std::chrono::hours(1),
                                     RunStart::kNew, &control));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  EXPECT_EQ(node.Ask(0), (Passes{1, 2}));

  control.Request(render::RunStop::kSuspend);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  // No more blocks once suspended: the request goes unanswered.
  node.AskOnly(0);
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 1, 2);
  node.Leave("the coordinator asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kSuspend);
  EXPECT_TRUE(figures->products.empty());
  EXPECT_EQ(PassesIn(directory / "checkpoint"),
            PassRanges({{.first = 0, .end = 2}}));
}

// A run given a time limit suspends once the limit has passed on the
// coordinator's clock, as on SIGTSTP
// (docs/adr/0042-a-time-limit-suspends-the-run.md): its render node is
// asked to stop, the film it sends is folded, the checkpoint written, and
// the run says the time limit stopped it. Later signals change nothing.
TEST_F(CheckpointsTest, ATimeLimitSuspendsTheRunOnceItRunsOut) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  render::RunControl control;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     [&](RunRequest& request) {
                       WithCheckpoints(directory, std::chrono::hours(1),
                                       RunStart::kNew, &control)(request);
                       request.time_limit = std::chrono::seconds(4);
                     });
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  EXPECT_EQ(node.Ask(0), (Passes{1, 2}));

  // A second short of the limit, the run goes on.
  run.clock().Advance(std::chrono::seconds(3));
  node.Beat(0);
  EXPECT_TRUE(node.StaysQuiet());
  EXPECT_EQ(control.requested(), render::RunStop::kNone);
  // At the limit, it suspends.
  run.clock().Advance(std::chrono::seconds(1));
  node.Beat(0);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  EXPECT_EQ(control.Signal(render::StopSignal::kInterrupt),
            render::SignalTaken::kIgnored);
  node.SendFilm(0, 1, 2);
  node.Leave("the coordinator asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kSuspend);
  EXPECT_EQ(figures->cause, StopCause::kTimeLimit);
  EXPECT_EQ(PassesIn(directory / "checkpoint"),
            PassRanges({{.first = 0, .end = 2}}));
}

// A suspend asked by a signal is not the time limit's.
TEST_F(CheckpointsTest, ASignalledSuspendIsNotOutOfTime) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  render::RunControl control;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     [&](RunRequest& request) {
                       WithCheckpoints(directory, std::chrono::hours(1),
                                       RunStart::kNew, &control)(request);
                       request.time_limit = std::chrono::hours(1);
                     });
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  control.Signal(render::StopSignal::kSuspend);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  node.SendFilm(0, 0, 1);
  node.Leave("the coordinator asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kSuspend);
  EXPECT_EQ(figures->cause, StopCause::kAsked);
}

TEST_F(CheckpointsTest, ACancelEndsTheRunAndDeletesTheCheckpoint) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  std::ofstream(directory / "checkpoint") << "an earlier checkpoint";
  render::RunControl control;
  CoordinatorRun run(*std::move(stage), 1, Cluster::kNo,
                     WithCheckpoints(directory, std::chrono::hours(1),
                                     RunStart::kNew, &control));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  control.Request(render::RunStop::kCancel);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kCancel);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
}

TEST_F(CheckpointsTest,
       TheLastRenderNodeLostLeavesACheckpointTheRunResumesFrom) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  {
    CoordinatorRun run(stage, 1, Cluster::kNo,
                       WithCheckpoints(directory, std::chrono::hours(1)));
    FakeRenderNode node(run.network(), 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
    node.SendFilm(0, 0, 1);
    EXPECT_EQ(node.Ask(0), (Passes{1, 2}));
    node.Vanish();
    const auto figures = run.Result();
    ASSERT_FALSE(figures.has_value());
    EXPECT_EQ(figures.error().code(), core::ErrorCode::kUnavailable);
    EXPECT_NE(figures.error().message().find("checkpoint"), std::string::npos)
        << figures.error().message();
  }
  EXPECT_EQ(PassesIn(directory / "checkpoint"),
            PassRanges({{.first = 0, .end = 1}}));

  // Resumed, by two render nodes this time, it hands out only the passes
  // the checkpoint lacks, and folds every pass once.
  CoordinatorRun resumed(
      stage, 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  FakeRenderNode first(resumed.network(), 1, 0, "render-01");
  FakeRenderNode second(resumed.network(), 1, 0, "render-02");
  ASSERT_TRUE(first.Join().has_value());
  EXPECT_EQ(first.AwaitFrame(), 0U);
  ASSERT_TRUE(second.Join().has_value());
  EXPECT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{1, 2}));
  EXPECT_EQ(second.Ask(0), (Passes{2, 3}));
  first.SendFilm(0, 1, 2);
  second.SendFilm(0, 2, 3);
  std::uint32_t folded = 3;
  while (folded < 8) {
    const Passes block = first.Ask(0);
    first.SendFilm(0, block.first, block.second);
    folded += block.second - block.first;
  }
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  // Each answers the end with its figures, which the run waits for.
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = resumed.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded,
            PassRanges({{.first = 0, .end = 8}}));
  EXPECT_EQ(figures->products.front().passes_folded, 8U);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
}

TEST_F(CheckpointsTest, RefusesToResumeFromTheCheckpointOfAnotherRun) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  ASSERT_TRUE(
      resume::WriteCheckpoint(
          (directory / "checkpoint").string(),
          {.umbra = "another",
           .commit = {},
           .scene = "shot.usda",
           .settings = "/Render/final",
           .layers = {{.identifier = "shot.usda", .sha1 = "0"}}},
          std::vector<render::CheckpointFrame>{{
              .frame = 1.0,
              .products = {{.file = "beauty.exr",
                            .resolution = {2, 2},
                            .data_origin = {0, 0},
                            .data_size = {2, 2},
                            .samples_per_pixel = 8,
                            .ranges = PassRanges({{.first = 0, .end = 1}}),
                            .vars = {{.name = "color",
                                      .channels = 4,
                                      .means = std::vector<float>(16, 0.5F)}}}},
              .files = {},
          }})
          .has_value());
  CoordinatorRun run(
      *std::move(opened), 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), core::ErrorCode::kFailedPrecondition)
      << figures.error().message();
  EXPECT_NE(figures.error().message().find("umbra's version"),
            std::string::npos)
      << figures.error().message();
  // umbra never deletes a checkpoint it cannot use.
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

// A checkpoint that cannot be read, cut short or overwritten, cannot be
// resumed either: the run refuses it as it refuses one of another run, and
// keeps it.
TEST_F(CheckpointsTest, RefusesToResumeFromACorruptCheckpoint) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  std::ofstream(directory / "checkpoint") << "not an OpenEXR file";
  CoordinatorRun run(
      *std::move(opened), 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), core::ErrorCode::kFailedPrecondition)
      << figures.error().message();
  EXPECT_TRUE(figures.error().message().starts_with(
      "the checkpoint cannot be resumed: "))
      << figures.error().message();
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

}  // namespace
}  // namespace umbra::coordinator
