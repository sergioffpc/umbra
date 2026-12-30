// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) writes checkpoints, and
// how it suspends, cancels and resumes its run.
//
// A render may last hours, and the machine may stop before it ends. So the
// coordinator node saves what it has folded of a frame in a file, the
// checkpoint (include/umbra/coordinator/checkpoint/checkpoint.h). A run that
// resumes from it renders only the passes that the checkpoint lacks.
//
// The test plays the render nodes by hand, over a network in memory, and moves
// the clock itself (tests/coordinator/run/fake_render_node.h). The tests check
// these properties:
//
// 1. While the run renders, the coordinator node writes a checkpoint every
//    interval. It sends no message to any render node for it.
// 2. A suspend asks each render node to stop. The coordinator node folds the
//    partial films that the render nodes send as they leave. Then it writes the
//    checkpoint and ends the run.
// 3. A suspend waits 15 s, and no longer, for a render node that sends no part
//    of its partial films and does not leave. The coordinator node warns of it
//    after 5 s, then loses it, and writes the checkpoint with what the others
//    sent. A heartbeat does not count. A render node whose partial film waits
//    for its turn is not held to the 15 s, unless it holds a grant too.
// 4. A cancel ends the run, and neither writes nor deletes a checkpoint.
// 5. A run that loses its last render node, with no cluster or no listener to
//    bring another, writes a checkpoint, then fails. So does a run whose frame
//    fits no device.
// 6. A run resumed from a checkpoint hands out only the passes the checkpoint
//    lacks. So every pass folds once, whichever render nodes join the run.
// 7. The coordinator node refuses a checkpoint it cannot resume from, and
//    leaves the file in place.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/image/product_file.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/transport/message.h"
#include "umbra/shared/film/zone_passes.h"
#include "umbra/shared/metric/device_kind.h"
#include "umbra/shared/product/film_value.h"
#include "umbra/shared/stage_digest/stage_digest.h"
#include "umbra/shared/stage_identity/stage_identity.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::quantity::PassCount;

using ::umbra::base::diagnostic::LogLevel;
using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::BeatFor;
using ::umbra::coordinator::run::scripted::Configure;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::kPatience;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tests of the checkpoints. The suite initializes StageRender once, before
// its first test.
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
    request.directory = directory.string();
    request.checkpoints = RunCheckpoints{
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

// Waits for a warning that contains `text` among `logged`, up to the test's
// patience. Returns whether one came.
bool AwaitWarning(const base::diagnostic::testing::LogCapture& logged,
                  std::string_view text) {
  const auto start = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - start < kPatience) {
    if (logged.TextAt(LogLevel::kWarning).contains(text)) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// The zone of the image tiles [first, end).
shared::product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::ImageTileIndex(first),
      .end = base::quantity::ImageTileIndex(end),
  };
}

// Returns the passes of `zone` of the one product of the checkpoint at
// `path`.
PassCount PassesIn(const std::filesystem::path& path,
                   shared::product::Zone zone = scripted::kZone) {
  const auto stored = checkpoint::ReadCheckpoint(path.string());
  EXPECT_TRUE(stored.has_value()) << stored.error().message();
  if (!stored.has_value() || stored->frame.products.size() != 1) {
    ADD_FAILURE() << "not one product";
    return {};
  }
  return stored->frame.products.front().passes.In(zone);
}

// A periodic checkpoint holds what has folded, and costs no render node a
// message. The image is 65 image tiles of 8 passes. The render node takes a
// zone of 64, and sends a partial film of their pass 0. The interval is 2 s,
// and the test moves the clock on by 3 s. The checkpoint holds pass 0 of those
// image tiles, the one pass folded, and not the passes the render node still
// holds. The run then completes, and deletes the checkpoint. The frame's
// report says that the checkpoint was written.
TEST_F(CheckpointsTest,
       AnIntervalWritesWhatIsFoldedWithNoMessageToARenderNode) {
  constexpr scripted::Resolution kRow{.width = 65 * 16, .height = 16};
  auto stage = StageRender::Open(scripted::StageOf(8, 1, kRow));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint.0001";
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::seconds(2)));
  FakeRenderNode node(run, 1);
  node.SetResolution(kRow);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
  node.SendFilm(0, 0, 1);
  // The coordinator node reads a render node's messages in order. So once it
  // answers this request, with the image tile left, it has folded the partial
  // film sent before.
  EXPECT_EQ(scripted::TilesOf(node.AskProduct(0)),
            (scripted::ImageTiles{64, 65}));

  run.clock().Advance(std::chrono::seconds(3));
  node.Beat(0);
  ASSERT_TRUE(AwaitFile(checkpoint));
  EXPECT_TRUE(node.StaysQuiet());
  const shared::product::Zone held{
      .first = base::quantity::ImageTileIndex(0),
      .end = base::quantity::ImageTileIndex(64),
  };
  EXPECT_EQ(PassesIn(checkpoint, held), PassCount(1));

  // The run completes, and the coordinator node deletes its checkpoint.
  shared::film::ZonePasses rest = scripted::TilePasses(0, 64, 1, 8);
  rest.Add(scripted::TilePasses(64, 65, 0, 8));
  node.SendZonesFilm(0, rest, 8.0F);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kNone);
  EXPECT_GE(figures->checkpoints.written.Value(), 1U);
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
  // The frame's report holds each checkpoint written while the frame rendered,
  // with its size in bytes. The checkpoint-io hint reads them.
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.checkpoints.size(), figures->checkpoints.written.Value());
  EXPECT_GT(report.checkpoints.front().bytes, base::quantity::Bytes());
}

// A run writes its checkpoint every 15 minutes of the coordinator node's clock
// (kCheckpointInterval), unless its request says otherwise.
//
// The render node leaves once its partial film folds. So the test can move the
// clock on by minutes, and the coordinator node loses no render node for its
// silence. The run belongs to a cluster, so it waits for another render node,
// and still writes its checkpoints.
TEST_F(CheckpointsTest, ARunCheckpointsEveryFifteenMinutesByDefault) {
  EXPECT_EQ(kCheckpointInterval, std::chrono::minutes(15));
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  const std::filesystem::path checkpoint = directory / "checkpoint.0001";
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         [&](RunRequest& request) {
                           request.directory = directory.string();
                           request.checkpoints = RunCheckpoints{
                               .build = {.version = "test", .commit = "test"},
                           };
                           request.control = &control;
                         });
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
  node.SendFilm(0, 0, 1);
  node.Leave("the test is done with it");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  // One second before the interval ends, the coordinator node has written no
  // checkpoint, however often it looked.
  run.clock().Advance(kCheckpointInterval - std::chrono::seconds(1));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_FALSE(std::filesystem::exists(checkpoint));
  // At the interval, the coordinator node writes one.
  run.clock().Advance(std::chrono::seconds(1));
  ASSERT_TRUE(AwaitFile(checkpoint));

  // The run writes a periodic checkpoint on a thread of its own, which may
  // still be at work. So the test first suspends the run, and reads the file
  // once the run has ended. The suspend waits for that thread. Then it writes
  // the checkpoint again, with the same passes, since no render node is left to
  // send more.
  control.Request(checkpoint::RunStop::kSuspend);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  // The run writes two checkpoints: the periodic one and the suspend's.
  EXPECT_EQ(figures->checkpoints.written.Value(), 2U);
  EXPECT_EQ(PassesIn(checkpoint), PassCount(1));
}

// A suspend stops the render nodes, folds the partial films they still send,
// writes a checkpoint, and then the image so far. The render node holds passes
// 1 to 7 when the suspend comes. It sends pass 1 before it leaves, so the
// checkpoint and the image hold passes 0 and 1.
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
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
  node.SendFilm(0, 0, 1);

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  // A suspended run hands out no more zones. The request goes unanswered.
  node.AskOnly(0);
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 1, 2);
  node.Leave("the coordinator node asked it to stop");
  EXPECT_EQ(node.Next().kind, MessageKind::kNone);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  EXPECT_TRUE(figures->products.empty());
  EXPECT_EQ(PassesIn(directory / "checkpoint.0001"), PassCount(2));
  EXPECT_EQ(image::PassesInFile((directory / "beauty.exr").string()),
            base::quantity::PassCount(2));
}

// A suspend does not wait for a render node that hangs. The image is a row of
// 128 image tiles of 8 passes, and each of two render nodes holds a zone of 64.
// Both are asked to stop. The first sends passes 0 and 1 of its zone, and
// leaves.
// The second goes on sending heartbeats, and nothing else: its device hangs,
// and its heartbeats come from a thread of their own.
//
//   clock, s    0          5                    15
//   render-02   ├─ kStop ──┼─ a warning ────────┼─ lost
//
// After 6 s, the coordinator node has warned of the second render node, and
// still waits. After 15 s it still does. After 17 s, it has lost it, and the
// run is suspended. The
// checkpoint holds the two passes of the first render node, and no pass of the
// zone that the second one held.
TEST_F(CheckpointsTest, ASuspendLosesARenderNodeThatOnlyBeatsFor15Seconds) {
  const base::diagnostic::testing::LogCapture logged;
  constexpr scripted::Resolution kRow{.width = 128 * 16, .height = 16};
  auto stage = StageRender::Open(scripted::StageOf(8, 1, kRow));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  const auto leaving_node = scripted::RowNode(run, 128, "render-01");
  const auto hung_node = scripted::RowNode(run, 128, "render-02");
  FakeRenderNode& leaving = *leaving_node;
  FakeRenderNode& hung = *hung_node;
  EXPECT_EQ(scripted::TilesOf(leaving.AskProduct(0)),
            (scripted::ImageTiles{0, 64}));
  EXPECT_EQ(scripted::TilesOf(hung.AskProduct(0)),
            (scripted::ImageTiles{64, 128}));

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(leaving.Next().kind, MessageKind::kStop);
  EXPECT_EQ(hung.Next().kind, MessageKind::kStop);
  leaving.SendZonesFilm(0, scripted::TilePasses(0, 64, 0, 2), 2.0F);
  leaving.Leave("the coordinator node asked it to stop");

  BeatFor(run, std::chrono::seconds(6), {&hung});
  EXPECT_TRUE(AwaitWarning(logged,
                           "render node 2 (render-02) was asked to "
                           "leave, and has sent no part of its films"));
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("Lost"));

  // At 15 s the render node is not lost yet: the bound is more than 15 s.
  BeatFor(run, std::chrono::seconds(9), {&hung});
  EXPECT_TRUE(hung.StaysQuiet());
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("Lost"));

  BeatFor(run, std::chrono::seconds(2), {&hung},
          scripted::Heartbeats::kMayFail);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  EXPECT_TRUE(logged.TextAt(LogLevel::kWarning)
                  .contains("Lost render node 2 (render-02): it sent no part "
                            "of its films for 15 s after it was asked to "
                            "leave"))
      << logged.TextAt(LogLevel::kWarning);
  const std::filesystem::path checkpoint = directory / "checkpoint.0001";
  EXPECT_EQ(PassesIn(checkpoint, ZoneOf(0, 64)), PassCount(2));
  EXPECT_EQ(PassesIn(checkpoint, ZoneOf(64, 128)), PassCount(0));
}

// A render node whose partial film waits for its turn is not held to the 15 s.
// One partial film of a product arrives at a time, so the wait is not the
// render node's doing. Two render nodes hold a zone of 64 image tiles each,
// and both are asked to stop. The first is granted its partial film. The
// second announces its own, which waits.
//
//   clock, s    0          10           20
//   render-01   ├─ grant ──┼─ header ───┼─ chunks
//   render-02   ├─ waits ───────────────┼─ grant, the partial film
//
// The first sends a part every 10 s, so it stays within the 15 s. The second
// has sent nothing for 20 s when its turn comes. It is not lost: it gets its
// grant, and the checkpoint holds the passes of both.
TEST_F(CheckpointsTest, ASuspendWaitsForARenderNodeWhoseFilmWaitsForItsTurn) {
  const base::diagnostic::testing::LogCapture logged;
  constexpr scripted::Resolution kRow{.width = 128 * 16, .height = 16};
  auto stage = StageRender::Open(scripted::StageOf(8, 1, kRow));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  const auto first_node = scripted::RowNode(run, 128, "render-01");
  const auto second_node = scripted::RowNode(run, 128, "render-02");
  FakeRenderNode& first = *first_node;
  FakeRenderNode& second = *second_node;
  EXPECT_EQ(scripted::TilesOf(first.AskProduct(0)),
            (scripted::ImageTiles{0, 64}));
  EXPECT_EQ(scripted::TilesOf(second.AskProduct(0)),
            (scripted::ImageTiles{64, 128}));

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(first.Next().kind, MessageKind::kStop);
  EXPECT_EQ(second.Next().kind, MessageKind::kStop);
  // The first pause comes once the first render node holds the grant. So the
  // partial film that the second one announces then waits.
  int pauses = 0;
  first.SendZonesFilmSlowly(0, scripted::TilePasses(0, 64, 0, 2), 2.0F, [&] {
    if (pauses++ == 0) {
      second.AnnounceFilm(0);
    }
    BeatFor(run, std::chrono::seconds(10), {&first, &second});
  });
  first.Leave("the coordinator node asked it to stop");

  EXPECT_EQ(second.Next().kind, MessageKind::kFilmSend);
  second.SendGrantedFilm(0, scripted::TilePasses(64, 128, 0, 3), 3.0F);
  second.Leave("the coordinator node asked it to stop");

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("render-02"))
      << logged.TextAt(LogLevel::kWarning);
  const std::filesystem::path checkpoint = directory / "checkpoint.0001";
  EXPECT_EQ(PassesIn(checkpoint, ZoneOf(0, 64)), PassCount(2));
  EXPECT_EQ(PassesIn(checkpoint, ZoneOf(64, 128)), PassCount(3));
}

// A render node that holds a grant is held to the 15 s, though another partial
// film of it waits. The one render node is granted its partial film, and
// announces a second one, which waits behind the first. It sends no part of
// either, so the wait is its own doing: the coordinator node loses it, and the
// run is suspended.
TEST_F(CheckpointsTest,
       ASuspendLosesARenderNodeThatHoldsAGrantAndSendsNothing) {
  const base::diagnostic::testing::LogCapture logged;
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode hung(run, 1, 0, "render-01");
  ASSERT_TRUE(hung.Join().has_value());
  EXPECT_EQ(hung.AwaitFrame(), 0U);
  EXPECT_EQ(hung.Ask(0), (Passes{0, 8}));

  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(hung.Next().kind, MessageKind::kStop);
  hung.AnnounceFilm(0);
  EXPECT_EQ(hung.Next().kind, MessageKind::kFilmSend);
  hung.AnnounceFilm(0);

  BeatFor(run, std::chrono::seconds(17), {&hung},
          scripted::Heartbeats::kMayFail);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  EXPECT_TRUE(logged.TextAt(LogLevel::kWarning)
                  .contains("Lost render node 1 (render-01): it sent no part "
                            "of its films for 15 s"))
      << logged.TextAt(LogLevel::kWarning);
}

// A cancel ends the run, and neither writes nor deletes anything. The run
// directory already holds a checkpoint. The coordinator node tells the render
// node that the run ended, and the file is as it was.
TEST_F(CheckpointsTest, ACancelEndsTheRunAndLeavesTheCheckpointAsItWas) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  std::ofstream(directory / "checkpoint.0001") << "an earlier checkpoint";
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));

  control.Request(checkpoint::RunStop::kCancel);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kCancel);
  std::string kept;
  std::getline(std::ifstream(directory / "checkpoint.0001"), kept);
  EXPECT_EQ(kept, "an earlier checkpoint");
  EXPECT_FALSE(std::filesystem::exists(directory / "beauty.exr"));
}

// A cancel of a resumed run leaves the checkpoint and the image of the frame in
// progress as the run before left them. The first run suspends after pass 0.
// The second folds pass 1, and is cancelled. The files still hold pass 0 alone.
TEST_F(CheckpointsTest, ACancelOfAResumedRunLeavesTheFrameAsItWas) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  for (const RunStart start : {RunStart::kNew, RunStart::kResume}) {
    const std::uint32_t pass = start == RunStart::kNew ? 0 : 1;
    checkpoint::RunControl control;
    CoordinatorNodeRun run(
        stage, 1, Cluster::kNo,
        WithCheckpoints(directory, std::chrono::hours(1), start, &control));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{pass, 8}));
    node.SendFilm(0, pass, pass + 1);
    if (start == RunStart::kNew) {
      control.Request(checkpoint::RunStop::kSuspend);
      EXPECT_EQ(node.Next().kind, MessageKind::kStop);
      node.Leave("the coordinator node asked it to stop");
    } else {
      control.Request(checkpoint::RunStop::kCancel);
      EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
    }
    ASSERT_TRUE(run.Result().has_value());
    EXPECT_EQ(PassesIn(directory / "checkpoint.0001"), PassCount(1));
    EXPECT_EQ(image::PassesInFile((directory / "beauty.exr").string()),
              base::quantity::PassCount(1));
  }
}

// A suspend writes the images it can. The first product has pass 0, and a
// directory has its image's name, so its write fails. The second has no pass,
// and gets no image. The run is suspended all the same, with its checkpoint.
TEST_F(CheckpointsTest, ASuspendGoesOnWithoutTheImagesItCannotWrite) {
  auto stage = StageRender::Open(scripted::StageOf(8, 2));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
  node.SendFilm(0, 0, 1);
  std::filesystem::create_directories(directory / "beauty.exr" / "in the way");
  node.AskOnly(0);
  EXPECT_NE(node.Next().kind, MessageKind::kNone);
  control.Request(checkpoint::RunStop::kSuspend);
  EXPECT_EQ(node.Next().kind, MessageKind::kStop);
  node.Leave("the coordinator node asked it to stop");
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  const auto stored =
      checkpoint::ReadCheckpoint((directory / "checkpoint.0001").string());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored->frame.products.size(), 2U);
  EXPECT_EQ(stored->frame.products.front().passes,
            shared::film::ZonePasses(scripted::kZone, PassCount(1)));
  EXPECT_TRUE(stored->frame.products.back().passes.IsEmpty());
  EXPECT_FALSE(std::filesystem::exists(directory / "second.exr"));
}

// When a run without a cluster loses its last render node, it writes a
// checkpoint and fails. A resumed run hands out only the passes the checkpoint
// lacks. The first run folds pass 0 and loses passes 1 to 7. Two render nodes
// join the second run. The first to ask gets passes 1 to 7, and the other
// none. In the end, each of the 8 passes has folded once.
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
    EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
    node.SendFilm(0, 0, 1);
    node.Vanish();
    const auto figures = run.Result();
    ASSERT_FALSE(figures.has_value());
    EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
    EXPECT_NE(figures.error().message().find("checkpoint"), std::string::npos)
        << figures.error().message();
  }
  EXPECT_EQ(PassesIn(directory / "checkpoint.0001"), PassCount(1));

  // Two render nodes join the resumed run.
  CoordinatorNodeRun resumed(
      stage, 1, Cluster::kNo,
      WithCheckpoints(directory, std::chrono::hours(1), RunStart::kResume));
  FakeRenderNode first(resumed, 1, 0, "render-01");
  FakeRenderNode second(resumed, 1, 0, "render-02");
  ASSERT_TRUE(first.Join().has_value());
  EXPECT_EQ(first.AwaitFrame(), 0U);
  ASSERT_TRUE(second.Join().has_value());
  EXPECT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{1, 8}));
  second.AskOnly(0);
  first.SendFilm(0, 1, 8);
  EXPECT_TRUE(first.NextZone().IsEmpty());
  EXPECT_TRUE(second.NextZone().IsEmpty());
  // Each render node sends its figures as it reads the end. The run waits for
  // them.
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = resumed.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(scripted::OneZone(figures->products.front().folded), PassCount(8));
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 8U);
  EXPECT_FALSE(std::filesystem::exists(directory / "checkpoint.0001"));
}

// A frame that ends on an error writes its checkpoint first, as a frame that
// loses its last render node does. Two render nodes join. The device of the
// first fits the frame, and the device of the second sits it out. The first
// folds pass 0 and is lost. No device is left that fits the frame, so the run
// fails. The checkpoint holds pass 0, and the error names the checkpoint.
TEST_F(CheckpointsTest, AFrameThatFitsNoDeviceLeavesACheckpointOfWhatFolded) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         WithCheckpoints(directory, std::chrono::hours(1)));
  FakeRenderNode fit(run, 1, 0, "render-01");
  ASSERT_TRUE(fit.Join().has_value());
  EXPECT_EQ(fit.AwaitFrame(), 0U);
  FakeRenderNode unfit(run, 1, 1, "render-02");
  ASSERT_TRUE(unfit.Join().has_value());
  EXPECT_EQ(unfit.AwaitFrame(), 0U);
  EXPECT_EQ(fit.Ask(0), (Passes{0, 8}));
  fit.SendFilm(0, 0, 1);
  fit.Vanish();

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kResourceExhausted);
  EXPECT_NE(figures.error().message().find("checkpoint"), std::string::npos)
      << figures.error().message();
  EXPECT_EQ(PassesIn(directory / "checkpoint.0001"), PassCount(1));
}

// A run of a cluster whose listener has failed does not wait for a render node
// that cannot join. The render node folds pass 0 of 8, and the listener fails.
// The run goes on until the render node is lost. Then nobody is left, and
// nobody can join. So the run writes the checkpoint, which holds pass 0, and
// fails with an error that names the listener's error and the checkpoint.
TEST_F(CheckpointsTest,
       AFailedListenerAndNoRenderNodeLeftLeaveACheckpointOfWhatFolded) {
  auto stage = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(stage.has_value());
  const std::filesystem::path directory = (*stage)->directory();
  checkpoint::RunControl control;
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kYes,
                         WithCheckpoints(directory, std::chrono::hours(1),
                                         RunStart::kNew, &control));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
  run.FailListener();
  EXPECT_FALSE(run.EndsWithin(scripted::kQuiet))
      << "the failed listener ended the run";
  node.SendFilm(0, 0, 1);
  node.Vanish();

  const bool ended = run.EndsWithin(kPatience);
  if (!ended) {
    // Ends the run, so that the test fails instead of hanging.
    control.Request(checkpoint::RunStop::kCancel);
  }
  ASSERT_TRUE(ended) << "the run waits for a render node that cannot join";
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
  EXPECT_NE(figures.error().message().find("accept: invalid argument"),
            std::string::npos)
      << figures.error().message();
  EXPECT_NE(figures.error().message().find("checkpoint"), std::string::npos)
      << figures.error().message();
  EXPECT_EQ(PassesIn(directory / "checkpoint.0001"), PassCount(1));
}

// A run refuses to resume from the checkpoint of another build, and keeps the
// file. The checkpoint names another version of umbra. The run fails with an
// error that says so.
TEST_F(CheckpointsTest, RefusesToResumeFromTheCheckpointOfAnotherRun) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  ASSERT_TRUE(
      checkpoint::WriteCheckpoint(
          (directory / "checkpoint.0001").string(),
          {.build = {.version = "another", .commit = {}},
           .scene = "shot.usda",
           .settings = "/Render/final",
           .kind = shared::metric::DeviceKind::kCpu,
           .layers = {{.identifier = "shot.usda", .sha1 = "0"}},
           .color_config = {}},
          checkpoint::CheckpointFrame{
              .time_code = base::quantity::TimeCode(1.0),
              .products = {{.file = "beauty.exr",
                            .resolution = {2, 2},
                            .data_origin = {0, 0},
                            .data_size = {2, 2},
                            .samples_per_pixel = base::quantity::SampleCount(8),
                            .passes = shared::film::ZonePasses(scripted::kZone,
                                                               PassCount(1)),
                            .view = {},
                            .samples = std::vector<float>(4, 1.0F),
                            .vars = {{.name = "color",
                                      .channels =
                                          base::quantity::ChannelCount(4),
                                      .value = shared::product::FilmValue::kXyz,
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
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint.0001"));
}

// A run refuses to resume under another color configuration, and keeps the
// checkpoint. The passes before and after would hold different colors for one
// scene.
//
// The test takes a real checkpoint of this run. It must record the color
// configuration of this process. The test changes only the digest of the
// configuration there, and resumes.
TEST_F(CheckpointsTest, RefusesToResumeUnderAnotherColorConfiguration) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  const std::string checkpoint = (directory / "checkpoint.0001").string();
  {
    CoordinatorNodeRun run(stage, 1, Cluster::kNo,
                           WithCheckpoints(directory, std::chrono::hours(1)));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
    node.SendFilm(0, 0, 1);
    node.Vanish();
    ASSERT_FALSE(run.Result().has_value());
  }
  auto stored = checkpoint::ReadCheckpoint(checkpoint);
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  const auto config = shared::stage_digest::ThisColorConfig();
  ASSERT_TRUE(config.has_value()) << config.error().message();
  EXPECT_EQ(stored->identity.color_config, *config);
  stored->identity.color_config.sha1 =
      "da39a3ee5e6b4b0d3255bfef95601890afd80709";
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
  EXPECT_NE(figures.error().message().find("the color configuration changed"),
            std::string::npos)
      << figures.error().message();
  EXPECT_TRUE(std::filesystem::exists(checkpoint));
}

// A run refuses a checkpoint whose color is not held as umbra holds it. The
// product film holds color as XYZ
// (include/umbra/base/colorimetry/colorimetry.h). A checkpoint that holds RGB
// has the same number of floats, so its means would fold into the product film
// and give wrong colors.
//
// The test takes a real checkpoint of this run and changes only what it says of
// its color. The build's version and commit usually tell another umbra's
// checkpoint apart. Two builds that do not know their commit look the same, and
// then only this check does.
TEST_F(CheckpointsTest, RefusesToResumeFilmsOfRgb) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::shared_ptr<StageRender> stage = *std::move(opened);
  const std::filesystem::path directory = stage->directory();
  const std::string checkpoint = (directory / "checkpoint.0001").string();
  {
    CoordinatorNodeRun run(stage, 1, Cluster::kNo,
                           WithCheckpoints(directory, std::chrono::hours(1)));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    EXPECT_EQ(node.AwaitFrame(), 0U);
    EXPECT_EQ(node.Ask(0), (Passes{0, 8}));
    node.SendFilm(0, 0, 1);
    node.Vanish();
    ASSERT_FALSE(run.Result().has_value());
  }
  auto stored = checkpoint::ReadCheckpoint(checkpoint);
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  checkpoint::CheckpointVar& color =
      stored->frame.products.front().vars.front();
  EXPECT_EQ(color.value, shared::product::FilmValue::kXyz);
  color.value = shared::product::FilmValue::kAsShown;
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

// A run refuses a checkpoint that it cannot read, and keeps the file. Here the
// file holds a line of text, as if another program had written over it.
TEST_F(CheckpointsTest, RefusesToResumeFromACorruptCheckpoint) {
  auto opened = StageRender::Open(scripted::StageOf(8));
  ASSERT_TRUE(opened.has_value());
  const std::filesystem::path directory = (*opened)->directory();
  std::ofstream(directory / "checkpoint.0001") << "not an OpenEXR file";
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
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint.0001"));
}

}  // namespace
}  // namespace umbra::coordinator::run
