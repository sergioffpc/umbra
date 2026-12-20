// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests when a frame's render phase starts and ends
// (FrameReport::render, include/umbra/coordinator/run/frame_report.h). The
// test plays a render node by hand over an InMemoryNetwork
// (tests/coordinator/run/fake_render_node.h). The render phase runs from
// the first kCommitted of the frame that the coordinator node receives to
// the frame's last partial film folded. What comes before the commit, such
// as a render node's start, counts in the frame's time alone.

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

// How long the render node of the test takes to start, between the frame's
// announcement and its commit.
constexpr std::chrono::milliseconds kSlowStart{1000};

class RenderPhaseTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A render node that takes kSlowStart to commit frame 0 counts in the
// frame's time, and not in its render phase. The render node then renders
// the frame's 2 passes, block by block.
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
