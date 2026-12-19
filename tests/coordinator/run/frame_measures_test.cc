// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests what the coordinator node measures of each render node over a frame
// (src/coordinator/run/frame_measures.h), through the frame's report. The test
// plays a render node by hand over an InMemoryNetwork, with a clock that
// the test steps (tests/coordinator/run/fake_render_node.h).
//
// The heartbeats of a render node say, for each device, whether its clocks
// are slowed down and why. The coordinator node counts the time since the
// heartbeat before for each device a heartbeat says is slowed down. The
// test sends a film after each heartbeat it times. The coordinator node grants
// the film only once it has read the heartbeat before it, so the clock
// does not move under the heartbeat.

#include <gtest/gtest.h>

#include <chrono>
#include <optional>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using std::chrono::milliseconds;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

class FrameMeasuresTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Returns the live figures of a device slowed down by `slowdown`, or of one
// that cannot tell, for none.
base::machine::LiveFigures SlowedBy(
    std::optional<base::machine::Slowdown> slowdown) {
  return {.waited = std::nullopt,
          .memory_used = std::nullopt,
          .memory_total = std::nullopt,
          .slowdown = slowdown,
          .busy = std::nullopt,
          .throttled = std::nullopt,
          .others = std::nullopt};
}

// A device slowed down counts, for its reason, the time since the
// heartbeat before. The render node's one device is too hot for the 3 s
// before its first heartbeat, then not slowed down for 2 s, then at its
// power cap for 4 s.
TEST_F(FrameMeasuresTest, ASlowedDownDeviceCountsTheTimeSinceTheBeatBefore) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const network::protocol::PassBlock first = node.AskProduct(0);
  run.clock().Advance(milliseconds(3000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kThermal)});
  node.SendFilm(0, first.passes.first, first.passes.end);
  run.clock().Advance(milliseconds(2000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kNone)});
  const network::protocol::PassBlock second = node.AskProduct(0);
  run.clock().Advance(milliseconds(4000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kPower)});
  node.SendFilm(0, second.passes.first, second.passes.end);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const NodeMeasures& measures =
      figures->frames.front().render_nodes.front().measures;
  ASSERT_EQ(measures.slowdowns.size(), 1U);
  EXPECT_EQ(measures.slowdowns.front().device, "cpu0");
  EXPECT_EQ(measures.slowdowns.front().thermal,
            contract::metric::PhaseTime(3.0));
  EXPECT_EQ(measures.slowdowns.front().power, contract::metric::PhaseTime(4.0));
}

// A device whose heartbeats cannot say whether it is slowed down has no
// slowdowns, so its report says null rather than 0.
TEST_F(FrameMeasuresTest, ADeviceThatCannotTellHasNoSlowdowns) {
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const network::protocol::PassBlock block = node.AskProduct(0);
  run.clock().Advance(milliseconds(1000));
  node.BeatWith(0, {SlowedBy(std::nullopt)});
  node.SendFilm(0, block.passes.first, block.passes.end);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  EXPECT_TRUE(
      figures->frames.front().render_nodes.front().measures.slowdowns.empty());
}

}  // namespace
}  // namespace umbra::coordinator::run
