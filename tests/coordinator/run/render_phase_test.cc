// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests when a frame's render phase starts and ends (FrameReport::render,
// include/umbra/coordinator/run/frame_report.h).
//
// The render phase is the time from the first commit of the frame that the
// coordinator node hears of (kCommitted) to the frame's last partial film
// folded. A render node may take long to start its devices before that commit.
// That start must not make the render look slow. So it counts in the frame's
// time (FrameReport::time) and not in the render phase.
//
// The test plays a render node by hand
// (tests/coordinator/run/fake_render_node.h). Both times are real time, and not
// of the clock that the test moves.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// How long the render node of the test takes to start, in real time, between
// the frame's announcement and its commit.
constexpr std::chrono::milliseconds kSlowStart{1000};

// The tests of the render phase. The suite initializes StageRender once, before
// its first test.
class RenderPhaseTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The time a render node takes to commit counts in the frame's time, and not in
// its render phase. The render node waits kSlowStart before it commits, then
// renders the frame's 2 passes at once. So the frame's time is at least
// kSlowStart, and the render phase is shorter.
TEST_F(RenderPhaseTest, ARenderNodeSlowToCommitCountsNotInTheRenderPhase) {
  constexpr std::uint32_t kSamples = 2;
  CoordinatorNodeRun run(kSamples, 1);
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(kSlowStart), 0U);
  for (std::uint32_t folded = 0; folded < kSamples;) {
    const Passes block = node.Ask(0);
    ASSERT_LT(block.first, block.second);
    node.SendFilm(0, block.first, block.second);
    folded += block.second - block.first;
  }
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  EXPECT_GE(report.time, kSlowStart);
  EXPECT_GT(report.render, contract::metric::PhaseTime::zero());
  EXPECT_LT(report.render, kSlowStart);
}

}  // namespace
}  // namespace umbra::coordinator::run
