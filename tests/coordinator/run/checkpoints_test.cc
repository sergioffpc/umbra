// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) writes checkpoints, and
// suspends, cancels and resumes its run. The test plays render nodes by hand
// over an InMemoryNetwork, with a clock that the test steps
// (tests/coordinator/run/fake_render_node.h).
//
// The checkpoint holds what the coordinator node folded, read from its own
// product film. The tests check these properties:
//
// 1. The coordinator node writes a periodic checkpoint without a message to any
//    render node.
// 2. A suspend asks each render node to stop. The coordinator node folds the
//    partial films that the render nodes send as they leave. Then it writes
//    the checkpoint and ends the run.
// 3. A cancel ends the run at once and deletes the checkpoint.
// 4. In a run without a cluster, losing the last render node leaves a
//    checkpoint behind.
// 5. A run resumed from a checkpoint hands out only the passes the
//    checkpoint lacks. So every pass folds once, whichever render nodes
//    join the run.
// 6. The coordinator node refuses, and keeps, a checkpoint it cannot resume.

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
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::contract::film::PassRanges;
using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::Configure;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::kPatience;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

class CheckpointsTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Configures a run's checkpoints. The run writes them into `directory`,
// every `interval`, and starts as `start` says. The run takes its stops
// from `control`, when it is given.
Configure WithCheckpoints(const std::filesystem::path& directory,
                          std::chrono::seconds interval,
                          RunStart start = RunStart::kNew,
                          checkpoint::RunControl* control = nullptr) {
  return [=](RunRequest& request) {
    request.checkpoints = RunCheckpoints{
        .path = (directory / "checkpoint").string(),
        .interval = interval,
        .build = {.version = "test", .commit = "test"},
        .start = start,
    };
    request.control = control;
  };
}

// Waits for a file at `path`, up to the test's patience. Returns whether
// the file appears.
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

// Returns the pass ranges of the one product of the checkpoint at `path`.
PassRanges PassesIn(const std::filesystem::path& path) {
  const auto stored = checkpoint::ReadCheckpoint(path.string());
  EXPECT_TRUE(stored.has_value()) << stored.error().message();
  if (!stored.has_value() || stored->frame.products.size() != 1) {
    ADD_FAILURE() << "not one product";
    return {};
  }
  return stored->frame.products.front().ranges;
}

// A checkpoint interval writes what has folded, and sends no render node a
// message. The interval is 2 s, and the clock moves on 3 s. The checkpoint
// holds pass 0, the one pass folded. A completed run then deletes it. The
// frame's report holds the checkpoint's write.
TEST_F(CheckpointsTest,
       AnIntervalWritesWhatIsFoldedWithNoMessageToARenderNode) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint";
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::seconds(2)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  // The coordinator node answers once the partial film before has folded. It
  // reads a render node's messages in order.
  const Passes held = node.Ask(0);

  run.clock().Advance(std::chrono::seconds(3));
  node.Beat(0);
  ASSERT_TRUE(AwaitFile(checkpoint));
  EXPECT_TRUE(node.StaysQuiet());
  EXPECT_EQ(PassesIn(checkpoint), PassRanges({BatchOf(0, 1)}));

  // The run completes, and the coordinator node deletes its checkpoint.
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
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kNone);
  EXPECT_GE(figures->checkpoints.written, 1U);
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
  // The frame's report holds each checkpoint written while it rendered,
  // with its bytes, for the checkpoint-io hint.
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.checkpoints.size(), figures->checkpoints.written);
  EXPECT_GT(report.checkpoints.front().bytes, base::quantity::Bytes());
}

// A run writes its checkpoint every kCheckpointInterval, unless its
// request says otherwise. kCheckpointInterval is 15 minutes of the
// coordinator node's clock.
//
// The render node leaves once its partial film folds. So the clock can move
// on by minutes without the coordinator node finding the render node silent.
// The run belongs to a cluster, so it waits for another render node. It
// keeps writing its checkpoints meanwhile.
TEST_F(CheckpointsTest, ARunCheckpointsEveryFifteenMinutesByDefault) {
  EXPECT_EQ(kCheckpointInterval, std::chrono::minutes(15));
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint";
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         [&](RunRequest& request) {
                           request.checkpoints = RunCheckpoints{
                               .path = checkpoint.string(),
                               .build = {.version = "test", .commit = "test"},
                           };
                           request.control = &control;
                         });
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  node.Leave("the test is done with it");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  // A second short of the interval, the coordinator node writes no checkpoint,
  // however many rounds it makes.
  run.clock().Advance(kCheckpointInterval - std::chrono::seconds(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
  // At the interval, the coordinator node writes one.
  run.clock().Advance(std::chrono::seconds(1));
  ASSERT_TRUE(AwaitFile(checkpoint));

  // The test reads the file only after the run ends and its periodic
  // writer is joined. The suspend waits for that writer. Then the suspend
  // writes the checkpoint once more, of the same passes. No render node
  // sends passes in between.
  control.Request(checkpoint::RunStop::kSuspend);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  // The run writes two checkpoints: the periodic one and the suspend's.
  EXPECT_EQ(figures->checkpoints.written, 2U);
  EXPECT_EQ(PassesIn(checkpoint), PassRanges({BatchOf(0, 1)}));
}

// A suspend stops the render nodes, folds the partial films they still
// send, and writes a checkpoint. The render node holds pass 1 when the
// suspend comes. Its last partial film folds, so the checkpoint holds passes
// 0 and 1.
TEST_F(CheckpointsTest,
       ASuspendStopsTheRenderNodesFoldsTheirFilmsAndCheckpoints) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
  node.SendFilm(0, 0, 1);
  EXPECT_EQ(node.Ask(0), (Passes{1, 2}));

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  // A suspended run hands out no more blocks. The request goes unanswered.
  node.AskOnly(0);
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 1, 2);
  node.Leave("the coordinator node asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  EXPECT_TRUE(figures->products.empty());
  EXPECT_EQ(PassesIn(directory / "checkpoint"), PassRanges({BatchOf(0, 2)}));
}

// A cancel ends the run and deletes its checkpoint. A checkpoint of an
// earlier run is in the run directory. The cancel ends the render node, and
// the file is gone.
TEST_F(CheckpointsTest, ACancelEndsTheRunAndDeletesTheCheckpoint) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  std::ofstream(directory / "checkpoint") << "an earlier checkpoint";
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 1}));

  control.Request(checkpoint::RunStop::kCancel);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kCancel);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
}

// When the run loses its last render node, it writes a checkpoint and
// fails. A resumed run hands out only the passes the checkpoint lacks. The
// first run folds pass 0 and loses pass 1. Two render nodes then render
// passes 1 to 8, and every pass folds once.
TEST_F(CheckpointsTest,
       TheLastRenderNodeLostLeavesACheckpointTheRunResumesFrom) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  {
    CoordinatorNodeRun run(stage, 1, Cluster::kNo,
                           WithCheckpoints(directory, std::chrono::hours(1)));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
    node.SendFilm(0, 0, 1);
    EXPECT_EQ(node.Ask(0), (Passes{1, 2}));
    node.Vanish();
    const auto figures = run.Result();
    ASSERT_FALSE(figures.has_value());
    EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
    EXPECT_NE(figures.error().message().find("checkpoint"), std::string::npos)
        << figures.error().message();
  }
  EXPECT_EQ(PassesIn(directory / "checkpoint"), PassRanges({BatchOf(0, 1)}));

  // Two render nodes resume the run this time. The run hands out only the
  // passes the checkpoint lacks, and folds every pass once.
  CoordinatorNodeRun resumed(
      stage, 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  FakeRenderNode first(resumed, 1, 0, "render-01");
  FakeRenderNode second(resumed, 1, 0, "render-02");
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
  // Each render node answers the end with its figures. The run waits for
  // them.
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = resumed.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded, PassRanges({BatchOf(0, 8)}));
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 8U);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint"));
}

// A run refuses to resume from a checkpoint another build wrote, and keeps
// the file. The checkpoint names another version of umbra, so the run fails
// before it hands out a pass.
TEST_F(CheckpointsTest, RefusesToResumeFromTheCheckpointOfAnotherRun) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  ASSERT_TRUE(
      checkpoint::WriteCheckpoint(
          (directory / "checkpoint").string(),
          {.build = {.version = "another", .commit = {}},
           .scene = "shot.usda",
           .settings = "/Render/final",
           .layers = {{.identifier = "shot.usda", .sha1 = "0"}}},
          checkpoint::CheckpointFrame{
              .time_code = base::quantity::TimeCode(1.0),
              .products = {{.file = "beauty.exr",
                            .resolution = {2, 2},
                            .data_origin = {0, 0},
                            .data_size = {2, 2},
                            .samples_per_pixel = base::quantity::SampleCount(8),
                            .ranges = PassRanges({BatchOf(0, 1)}),
                            .samples = std::vector<float>(4, 1.0F),
                            .vars = {{.name = "color",
                                      .channels = 4,
                                      .value =
                                          contract::product::FilmValue::kXyz,
                                      .means = std::vector<float>(16, 0.5F)}}}},
              .files = {},
          })
          .has_value());
  CoordinatorNodeRun run(
      *std::move(opened), 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kFailedPrecondition)
      << figures.error().message();
  EXPECT_NE(figures.error().message().find("umbra's version"),
            std::string::npos)
      << figures.error().message();
  // umbra never deletes a checkpoint it cannot use.
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

// A checkpoint whose color holds RGB cannot be resumed. Its means would
// fold into a product film of XYZ. The checkpoint matches this run and this
// build in everything else. A build of an unknown commit tells its
// checkpoints from another build's by the color alone.
TEST_F(CheckpointsTest, RefusesToResumeFilmsOfRgb) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  const std::string checkpoint = (directory / "checkpoint").string();
  {
    CoordinatorNodeRun run(stage, 1, Cluster::kNo,
                           WithCheckpoints(directory, std::chrono::hours(1)));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{0, 1}));
    node.SendFilm(0, 0, 1);
    EXPECT_EQ(node.Ask(0), (Passes{1, 2}));
    node.Vanish();
    ASSERT_FALSE(run.Result().has_value());
  }
  auto stored = checkpoint::ReadCheckpoint(checkpoint);
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  checkpoint::CheckpointVar& color =
      stored->frame.products.front().vars.front();
  EXPECT_EQ(color.value, contract::product::FilmValue::kXyz);
  color.value = contract::product::FilmValue::kAsShown;
  ASSERT_TRUE(
      checkpoint::WriteCheckpoint(checkpoint, stored->identity, stored->frame)
          .has_value());

  CoordinatorNodeRun resumed(
      stage, 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  const auto figures = resumed.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kFailedPrecondition)
      << figures.error().message();
  EXPECT_TRUE(std::filesystem::exists(checkpoint));
}

// A checkpoint that cannot be read cannot be resumed either. The file may
// be cut short or overwritten. The run refuses it, as it refuses another
// run's checkpoint, and keeps the file.
TEST_F(CheckpointsTest, RefusesToResumeFromACorruptCheckpoint) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  std::ofstream(directory / "checkpoint") << "not an OpenEXR file";
  CoordinatorNodeRun run(
      *std::move(opened), 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kFailedPrecondition)
      << figures.error().message();
  EXPECT_TRUE(figures.error().message().starts_with(
      "the checkpoint cannot be resumed: "))
      << figures.error().message();
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

}  // namespace
}  // namespace umbra::coordinator::run
