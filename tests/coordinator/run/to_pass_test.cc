// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tests of a run that stops each frame at a pass (RunRequest::to_pass), and
// of the runs that go on from there. Each test plays the render node by hand
// (fake_render_node.h). The scene has one product of 8 samples per pixel, whose
// file carries the frame's number.

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/image/product_file.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::quantity::PassCount;
using ::umbra::contract::film::PassRanges;
using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::Configure;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::kPatience;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tests, over one stage and its run directory. The suite initializes
// StageRender once, before its first test.
class ToPassTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }

  void SetUp() override { Open(1); }

  // Opens the stage with `products` products. The second, if any, has 2 samples
  // per pixel.
  void Open(std::uint32_t products) {
    std::string usda = scripted::StageOf(8, products);
    const auto replace = [&usda](std::string_view old, std::string_view by) {
      usda.replace(usda.find(old), old.size(), by);
    };
    replace("beauty.exr", "beauty.$F4.exr");
    if (products > 1) {
      replace("\"second.exr\"",
              "\"second.$F4.exr\"\n        int umbra:samplesPerPixel = 2");
    }
    auto opened = StageRender::Open(usda);
    ASSERT_TRUE(opened.has_value()) << opened.error().message();
    stage_ = *std::move(opened);
  }

  // Configures a run that starts as `start` says, and stops at `to_pass`.
  // `ended_` counts the frames that it reports as ended.
  Configure With(RunStart start, std::optional<PassCount> to_pass) {
    ended_ = 0;
    return [this, start, to_pass](RunRequest& request) {
      request.directory = stage_->directory().string();
      request.to_pass = to_pass;
      request.checkpoints = RunCheckpoints{
          .interval = std::chrono::hours(1),
          .build = {.version = "test", .commit = "test"},
          .start = start,
      };
      request.frame_ended = [this](const FrameReport&) { ++ended_; };
    };
  }

  // The file `name` of the run directory.
  [[nodiscard]] std::filesystem::path File(std::string_view name) const {
    return stage_->directory() / name;
  }

  // The passes that the image `name` holds, or 0 when there is none.
  [[nodiscard]] std::uint32_t ImagePasses(std::string_view name) const {
    return image::PassesInFile(File(name).string())
        .value_or(PassCount())
        .Value();
  }

  // The passes that the checkpoint `name` holds of its one product.
  [[nodiscard]] PassRanges CheckpointPasses(std::string_view name) const {
    const auto stored = checkpoint::ReadCheckpoint(File(name).string());
    EXPECT_TRUE(stored.has_value()) << stored.error().message();
    return stored.has_value()
               ? stored->frame.products.front().ranges.In(scripted::kZone)
               : PassRanges();
  }

  // Writes the checkpoint `name` again, as if its one product held `ranges`.
  void SetCheckpointPasses(std::string_view name, const PassRanges& ranges) {
    const std::string file = File(name).string();
    auto stored = checkpoint::ReadCheckpoint(file);
    ASSERT_TRUE(stored.has_value()) << stored.error().message();
    stored->frame.products.front().ranges =
        contract::film::ZonePasses(scripted::kZone, ranges);
    ASSERT_TRUE(
        checkpoint::WriteCheckpoint(file, stored->identity, stored->frame)
            .has_value());
  }

  // Has `node` render `passes` passes of frame `frame`, and expects that no
  // more are left.
  static void Render(FakeRenderNode& node, std::uint32_t frame,
                     std::uint32_t passes) {
    std::uint32_t folded = 0;
    while (folded < passes) {
      const Passes block = node.Ask(frame);
      ASSERT_LT(block.first, block.second);
      node.SendFilm(frame, block.first, block.second);
      folded += block.second - block.first;
    }
    EXPECT_EQ(folded, passes);
    EXPECT_TRUE(node.NextBlock().IsEmpty());
  }

  // Runs `frames` new frames up to pass 4, and expects them all unfinished.
  void RunToPassFour(std::uint32_t frames) {
    CoordinatorNodeRun run(stage_, frames, Cluster::kNo,
                           With(RunStart::kNew, PassCount(4)));
    FakeRenderNode node(run, 1);
    ASSERT_TRUE(node.Join().has_value());
    for (std::uint32_t frame = 0; frame < frames; ++frame) {
      EXPECT_EQ(node.AwaitFrame(), frame);
      Render(node, frame, 4);
    }
    EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
    const auto figures = run.Result();
    ASSERT_TRUE(figures.has_value()) << figures.error().message();
    EXPECT_EQ(figures->stopped, checkpoint::RunStop::kNone);
    EXPECT_EQ(figures->unfinished.Value(), frames);
  }

  std::shared_ptr<StageRender> stage_;
  std::atomic<std::uint32_t> ended_ = 0;
};

// Each frame stops at pass 4 of its 8, with its checkpoint and its image. No
// frame is reported as ended.
TEST_F(ToPassTest, EachFrameStopsAtThePassWithItsCheckpointAndItsImage) {
  RunToPassFour(2);
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"), PassRanges({BatchOf(0, 4)}));
  EXPECT_EQ(CheckpointPasses("checkpoint.0002"), PassRanges({BatchOf(0, 4)}));
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 4U);
  EXPECT_EQ(ImagePasses("beauty.0002.exr"), 4U);
  EXPECT_EQ(ended_, 0U);
}

// The same run without a pass to stop at renders passes 4 to 7 of each frame.
// The images are then whole, and no checkpoint is left.
TEST_F(ToPassTest, ARunWithoutThePassFinishesEveryFrame) {
  RunToPassFour(2);
  CoordinatorNodeRun run(stage_, 2, Cluster::kNo,
                         With(RunStart::kResume, std::nullopt));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  Render(node, 0, 4);
  EXPECT_EQ(node.AwaitFrame(), 1U);
  Render(node, 1, 4);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 0U);
  ASSERT_EQ(figures->products.size(), 2U);
  EXPECT_EQ(scripted::OneZone(figures->products.back().folded),
            PassRanges({BatchOf(0, 8)}));
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 8U);
  EXPECT_EQ(ImagePasses("beauty.0002.exr"), 8U);
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0001")));
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0002")));
  EXPECT_EQ(ended_, 2U);
}

// A pass beyond the product's last one finishes the frame.
TEST_F(ToPassTest, APassBeyondTheLastFinishesTheFrame) {
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kNew, PassCount(100)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  Render(node, 0, 8);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 0U);
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 8U);
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0001")));
  EXPECT_EQ(ended_, 1U);
}

// Frames that already hold the passes asked for render nothing. No render node
// ever joins this run. The image that is missing is written again from its
// checkpoint, and every frame stays unfinished.
TEST_F(ToPassTest, FramesFarEnoughRenderNothingAndGetTheirMissingImage) {
  RunToPassFour(2);
  std::filesystem::remove(File("beauty.0002.exr"));
  CoordinatorNodeRun run(stage_, 2, Cluster::kNo,
                         With(RunStart::kResume, PassCount(3)));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 2U);
  EXPECT_EQ(ImagePasses("beauty.0002.exr"), 4U);
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"), PassRanges({BatchOf(0, 4)}));
  EXPECT_EQ(CheckpointPasses("checkpoint.0002"), PassRanges({BatchOf(0, 4)}));
  EXPECT_EQ(ended_, 0U);
}

// A run that stopped between the checkpoint and the image of its last pass
// leaves a checkpoint of every pass. The next run writes the image from it,
// with no render node, and the frame is finished.
TEST_F(ToPassTest, ACheckpointOfEveryPassBecomesTheFinalImage) {
  RunToPassFour(1);
  SetCheckpointPasses("checkpoint.0001", PassRanges({BatchOf(0, 8)}));
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kResume, std::nullopt));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 0U);
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 8U);
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0001")));
  EXPECT_EQ(ended_, 1U);
}

// A finished frame between two unfinished ones is left alone. Frame 2 has its
// image and no checkpoint, so the run goes from frame 1 to frame 3.
TEST_F(ToPassTest, AFinishedFrameInTheMiddleIsSkipped) {
  RunToPassFour(3);
  std::filesystem::remove(File("checkpoint.0002"));
  CoordinatorNodeRun run(stage_, 3, Cluster::kNo,
                         With(RunStart::kResume, std::nullopt));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  Render(node, 0, 4);
  EXPECT_EQ(node.AwaitFrame(), 2U);
  Render(node, 2, 4);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
  EXPECT_EQ(ImagePasses("beauty.0002.exr"), 4U);
  EXPECT_EQ(ImagePasses("beauty.0003.exr"), 8U);
}

// The checkpoint of a finished frame stays until the next frame has one, even
// one with no pass. So a run stopped at any moment finds a checkpoint. Frame 1
// goes on from its checkpoint and finishes, and frame 2 has not rendered yet.
//
// The checkpoint also stays until the frame is reported, which waits for the
// render node's figures. A run killed before the report has to write the stats
// file of the frame later, and only the checkpoint tells it so.
TEST_F(ToPassTest, TheCheckpointOfAFinishedFrameGoesOnceTheNextHasOne) {
  RunToPassFour(1);
  CoordinatorNodeRun run(stage_, 2, Cluster::kNo,
                         With(RunStart::kResume, std::nullopt));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  Render(node, 0, 4);
  EXPECT_EQ(node.AwaitFrame(), 1U);
  std::this_thread::sleep_for(scripted::kQuiet);
  EXPECT_TRUE(std::filesystem::exists(File("checkpoint.0001")));
  EXPECT_EQ(ended_, 0U);
  ASSERT_TRUE(node.SendFigures(0));
  const auto start = std::chrono::steady_clock::now();
  while (std::filesystem::exists(File("checkpoint.0001")) &&
         std::chrono::steady_clock::now() - start < kPatience) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0001")));
  EXPECT_EQ(CheckpointPasses("checkpoint.0002"), PassRanges());
  Render(node, 1, 8);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
  EXPECT_FALSE(std::filesystem::exists(File("checkpoint.0002")));
}

// The pass is a total. A second run up to pass 6 renders passes 4 and 5 alone,
// and writes the images again.
TEST_F(ToPassTest, AHigherPassRendersOnlyThePassesThatAreMissing) {
  RunToPassFour(2);
  CoordinatorNodeRun run(stage_, 2, Cluster::kNo,
                         With(RunStart::kResume, PassCount(6)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  for (std::uint32_t frame = 0; frame < 2; ++frame) {
    EXPECT_EQ(node.AwaitFrame(), frame);
    Render(node, frame, 2);
  }
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 2U);
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"), PassRanges({BatchOf(0, 6)}));
  EXPECT_EQ(CheckpointPasses("checkpoint.0002"), PassRanges({BatchOf(0, 6)}));
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 6U);
  EXPECT_EQ(ImagePasses("beauty.0002.exr"), 6U);
}

// Two render nodes share the passes before the one to stop at.
TEST_F(ToPassTest, TwoRenderNodesStopAtThePassTogether) {
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kNew, PassCount(4)));
  FakeRenderNode first(run, 1, 0, "render-01");
  FakeRenderNode second(run, 1, 0, "render-02");
  ASSERT_TRUE(first.Join().has_value());
  EXPECT_EQ(first.AwaitFrame(), 0U);
  ASSERT_TRUE(second.Join().has_value());
  EXPECT_EQ(second.AwaitFrame(), 0U);
  const Passes taken = second.Ask(0);
  ASSERT_LT(taken.first, taken.second);
  second.SendFilm(0, taken.first, taken.second);
  Render(first, 0, 4 - (taken.second - taken.first));
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 1U);
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"), PassRanges({BatchOf(0, 4)}));
}

// A product with fewer passes than the one to stop at gets all of its own. The
// frame is still unfinished, for the sake of the other product.
TEST_F(ToPassTest, AProductOfFewerPassesStopsAtItsLast) {
  Open(2);
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kNew, PassCount(4)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  std::uint32_t folded = 0;
  while (folded < 4 + 2) {
    network::protocol::PassBlock block = node.AskProduct(0);
    if (block.passes.IsEmpty()) {
      // It says that the other product has no passes left. The answer follows.
      block = node.NextProductBlock();
    }
    const std::uint32_t first = block.passes.first.Value();
    const std::uint32_t end = block.passes.end.Value();
    ASSERT_LT(first, end);
    node.SendPartialFilm(0, block.product.product.Value(), first, end);
    folded += end - first;
  }
  // It sends its figures once it reads the end, after the last empty block.
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 1U);
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 4U);
  EXPECT_EQ(ImagePasses("second.0001.exr"), 2U);
  EXPECT_TRUE(std::filesystem::exists(File("checkpoint.0001")));
}

// A run that stopped between the checkpoint and the image leaves an image of
// fewer passes than its checkpoint. The next run writes it again.
TEST_F(ToPassTest, AnImageBehindItsCheckpointIsWrittenAgain) {
  RunToPassFour(1);
  SetCheckpointPasses("checkpoint.0001", PassRanges({BatchOf(0, 6)}));
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kResume, PassCount(4)));
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->unfinished.Value(), 1U);
  EXPECT_EQ(ImagePasses("beauty.0001.exr"), 6U);
}

// A checkpoint may hold passes beyond a gap, when a render node was late with
// its own. The run up to pass 4 fills the gap before pass 4 alone.
TEST_F(ToPassTest, OnlyTheGapBeforeThePassIsRendered) {
  RunToPassFour(1);
  SetCheckpointPasses("checkpoint.0001",
                      PassRanges({BatchOf(0, 2), BatchOf(6, 7)}));
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kResume, PassCount(4)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  Render(node, 0, 2);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"),
            PassRanges({BatchOf(0, 4), BatchOf(6, 7)}));
}

// An image that cannot be written fails the run. Its checkpoint is written
// first, so no pass is lost. Here a directory has the image's name.
TEST_F(ToPassTest, AnImageThatCannotBeWrittenLeavesTheCheckpoint) {
  CoordinatorNodeRun run(stage_, 1, Cluster::kNo,
                         With(RunStart::kNew, PassCount(4)));
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  EXPECT_EQ(node.AwaitFrame(), 0U);
  std::filesystem::create_directories(File("beauty.0001.exr") / "in the way");
  Render(node, 0, 4);
  EXPECT_FALSE(run.Result().has_value());
  EXPECT_EQ(CheckpointPasses("checkpoint.0001"), PassRanges({BatchOf(0, 4)}));
}

// A render node lost while the run writes images from checkpoints is not waited
// for. The test holds the write of frame 1 back. The render node joins, and
// closes its connection. Its process still runs, so the run's caller goes on
// saying that it may join. The run then fails as frame 2 starts, since nobody
// is left to render it.
TEST_F(ToPassTest, ARenderNodeLostBetweenFramesIsNotWaitedFor) {
  RunToPassFour(1);
  SetCheckpointPasses("checkpoint.0001", PassRanges({BatchOf(0, 8)}));
  std::atomic<Awaited> outlook{Awaited::kMayJoin};
  std::atomic<bool> held{true};
  const Configure with = With(RunStart::kResume, std::nullopt);
  CoordinatorNodeRun run(
      stage_, 2, Cluster::kNo, [&with, &outlook, &held](RunRequest& request) {
        with(request);
        request.awaited = [&outlook] { return outlook.load(); };
        request.writing = [&held](base::quantity::FrameIndex) {
          while (held) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        };
      });
  FakeRenderNode node(run, 1);
  const bool joined = node.Join().has_value();
  node.Vanish();
  std::this_thread::sleep_for(scripted::kQuiet);
  held = false;
  const bool ended = run.EndsWithin(kPatience);
  // Ends a run that waits, so that the test fails instead of hanging.
  outlook = Awaited::kGone;
  EXPECT_TRUE(joined);
  EXPECT_TRUE(ended) << "the run waits for a render node it lost";
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
}

}  // namespace
}  // namespace umbra::coordinator::run
