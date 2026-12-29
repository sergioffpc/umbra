// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests what the coordinator node measures of each render node over a frame
// (src/coordinator/run/frame_measures.h). The tests read it in the frame's
// report. They cover the time that each device ran slowed down.
//
// A device that gets too hot, or reaches its power limit, slows itself down
// (include/umbra/base/machine/live_devices.h). Each heartbeat of a render node
// says whether each of its devices is slowed down now, and why. A heartbeat
// says nothing of how long that lasted. So the coordinator node counts the
// whole time since the heartbeat before. For the first heartbeat, it counts
// from when the render node started to take part in the frame.
//
// They also cover the passes of a render node's films. A film may hold part of
// the image, so it holds a part of a pass of the image. The measures add those
// parts, and round only their sum to whole passes.
//
// The test plays a render node by hand, and moves the clock itself
// (tests/coordinator/run/fake_render_node.h). After each heartbeat it sends a
// message that the coordinator node answers, and waits for the answer. The
// coordinator node reads the messages in order. So once it answers, it has read
// the heartbeat, and the test may move the clock again.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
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
using ::umbra::coordinator::run::scripted::RowNode;
using ::umbra::coordinator::run::scripted::RowRun;
using ::umbra::coordinator::run::scripted::TilePasses;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tests of what a frame measures. The suite initializes StageRender once,
// before its first test.
class FrameMeasuresTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Returns the live figures of a device that `slowdown` slows down. With none,
// the device cannot tell whether it is slowed down.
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

// Each heartbeat counts the time since the heartbeat before, for the reason it
// gives. The render node has one device:
//
// 1. It is too hot at the first heartbeat, after 3 s.
// 2. It is not slowed down at the second, 2 s later.
// 3. It is at its power limit at the third, 4 s later.
//
// So the report counts 3 s of heat and 4 s of power, and leaves the 2 s between
// them out.
TEST_F(FrameMeasuresTest, ASlowedDownDeviceCountsTheTimeSinceTheBeatBefore) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const network::protocol::HandedZone taken = node.AskProduct(0);
  run.clock().Advance(milliseconds(3000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kThermal)});
  node.SendFilm(0, 0, 1);
  run.clock().Advance(milliseconds(2000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kNone)});
  // The coordinator node reads the render node's messages in order. So once it
  // grants the next partial film, it has read the heartbeat before, and the
  // clock may move on.
  node.SendFilm(0, 1, 2);
  run.clock().Advance(milliseconds(4000));
  node.BeatWith(0, {SlowedBy(base::machine::Slowdown::kPower)});
  node.SendFilm(0, 2, taken.passes.end.Value());
  EXPECT_TRUE(node.NextZone().IsEmpty());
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
// slowdowns in the measures. An entry of 0 s would say that it was never slowed
// down.
TEST_F(FrameMeasuresTest, ADeviceThatCannotTellHasNoSlowdowns) {
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode node(run, 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const network::protocol::HandedZone taken = node.AskProduct(0);
  run.clock().Advance(milliseconds(1000));
  node.BeatWith(0, {SlowedBy(std::nullopt)});
  node.SendFilm(0, taken.passes);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  EXPECT_TRUE(
      figures->frames.front().render_nodes.front().measures.slowdowns.empty());
}

// A render node's passes are counted once, whatever its films hold. The image
// is 128 image tiles of 1 pass, and the render node sends two films, each of
// half the image: 0.5 passes of the image each. They make 1 pass, not the 2
// that rounding each film would give. The films come 0.5 s apart, from the
// first zone on, so the render node rendered 1 pass of the image per second.
TEST_F(FrameMeasuresTest, CountsThePassesOfFilmsOfPartOfTheImageOnce) {
  constexpr std::uint32_t kImageTiles = 128;
  const auto run = RowRun(1, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  static_cast<void>(node->AskProduct(0));
  run->clock().Advance(milliseconds(500));
  node->SendZonesFilm(0, TilePasses(0, 64, 0, 1), 1.0F);
  static_cast<void>(node->AskProduct(0));
  run->clock().Advance(milliseconds(500));
  node->SendZonesFilm(0, TilePasses(64, 128, 0, 1), 1.0F);
  EXPECT_TRUE(node->NextZone().IsEmpty());
  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);

  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const NodeMeasures& measures =
      figures->frames.front().render_nodes.front().measures;
  EXPECT_EQ(measures.passes, base::quantity::PassTotal(1));
  ASSERT_TRUE(measures.rate.has_value());
  EXPECT_DOUBLE_EQ(*measures.rate, 1.0);
}

}  // namespace
}  // namespace umbra::coordinator::run
