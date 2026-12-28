// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node chooses each render node's film interval T, the
// time between two of its partial films
// (include/umbra/coordinator/run/film_interval.h).
//
// Each partial film takes some of the coordinator node's time. With many render
// nodes, or large images, the partial films could take all of it. So T is the
// shortest interval that keeps the partial films of every render node within a
// share f of that time. With N render nodes, whose partial films each cost C
// seconds:
//
//   T = N·C/f, from 1 s to 60 s
//
// For example, 4 render nodes whose partial films cost 0.3 s each, within
// f = 0.1, give T = 4 × 0.3 s / 0.1 = 12 s.
//
// The first two tests check the rule and the measure of the cost alone, on
// figures given by hand. The later tests check what a coordinator node does
// with them. The test plays the render nodes by hand, and moves the clock
// itself (tests/coordinator/run/fake_render_node.h).
//
// A partial film's cost is the time from its grant to its fold, on the
// coordinator node's clock. So the test moves the clock after the grant, before
// it sends the partial film. It reads T in the next zone, which carries it.
// For that, the image is a row of image tiles of 1000 passes, and each partial
// film holds one pass of its zone. The zones that follow are small, so the
// row has image tiles enough for every zone the test asks for. These tests
// show three properties:
//
// 1. A render node's first zone carries a T of 1 s.
// 2. The render node's first partial film sets its T.
// 3. T follows the render nodes that join and leave, since N counts them.

#include "umbra/coordinator/run/film_interval.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using std::chrono::duration;
using std::chrono::milliseconds;
using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tolerance, in seconds, between a T read back and the T the test
// computes. The budget f is a float, which rounds a T in its last digits.
constexpr double kNear = 1e-5;

// The image tiles of the row of the tests that ask for zone after zone.
constexpr std::uint32_t kImageTiles = 100;

// The T that `taken` carries, in seconds.
double SecondsOf(const network::protocol::HandedZone& taken) {
  return duration<double>(taken.film_interval).count();
}

// Has `node` send a partial film of the first pass of `taken`, whose cost is
// `cost`, then ask for the next zone and return it.
network::protocol::HandedZone FilmAndAsk(
    FakeRenderNode& node, const network::protocol::HandedZone& taken,
    scripted::ManualClock& clock, milliseconds cost) {
  const std::uint32_t first = taken.passes.first.Value();
  node.SendFilmCosting(0, BatchOf(first, first + 1), clock, cost);
  return node.AskProduct(0);
}

// The tests of the film interval. The suite initializes StageRender once,
// before its first test.
class FilmIntervalTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The rule gives the T that keeps the partial films within the budget, and
// holds it from 1 s to 60 s. Three cases show it:
//
// 1. 4 render nodes whose partial films cost 0.3 s get
//    T = 4 × 0.3 s / 0.1 = 12 s.
// 2. 4 render nodes whose partial films cost 4 ms would need only 0.16 s, and
//    get 1 s.
// 3. One render node whose partial films cost 7 s would need 70 s, and gets
//    60 s.
//
// T is held only in the third case, where the partial films take more than the
// budget.
TEST_F(FilmIntervalTest, TheRuleKeepsTheFilmsWithinTheBudget) {
  const FilmInterval twelve =
      FilmIntervalOf(duration<double>(0.3), base::quantity::RenderNodeCount(4));
  EXPECT_NEAR(twelve.interval.count(), 12.0, kNear);
  EXPECT_NEAR(twelve.wanted.count(), 12.0, kNear);
  EXPECT_EQ(twelve.render_nodes, base::quantity::RenderNodeCount(4));
  EXPECT_FALSE(twelve.IsHeld());

  const FilmInterval fast = FilmIntervalOf(duration<double>(0.004),
                                           base::quantity::RenderNodeCount(4));
  EXPECT_EQ(fast.interval, kShortestFilmInterval);
  EXPECT_FALSE(fast.IsHeld());

  const FilmInterval slow =
      FilmIntervalOf(duration<double>(7.0), base::quantity::RenderNodeCount(1));
  EXPECT_EQ(slow.interval, kLongestFilmInterval);
  EXPECT_NEAR(slow.wanted.count(), 70.0, kNear);
  EXPECT_TRUE(slow.IsHeld());
}

// A render node's cost is the sum of its products' costs, and each product's
// cost is smoothed. So one slow partial film moves T little. The first partial
// film of a product sets its cost, and each later one moves it a quarter of the
// way. Here a cost of 0.4 s meets a partial film of 0.8 s, and becomes 0.5 s.
TEST_F(FilmIntervalTest, TheCostSumsTheSmoothedCostOfEachProduct) {
  FilmCosts costs;
  EXPECT_FALSE(costs.PerInterval().has_value());
  costs.Add(base::quantity::ProductIndex(0), duration<double>(0.4));
  costs.Add(base::quantity::ProductIndex(1), duration<double>(0.2));
  ASSERT_TRUE(costs.PerInterval().has_value());
  EXPECT_NEAR(costs.PerInterval()->count(), 0.6, kNear);
  costs.Add(base::quantity::ProductIndex(0), duration<double>(0.8));
  EXPECT_NEAR(costs.PerInterval()->count(), 0.5 + 0.2, kNear);
}

// A render node's T starts at 1 s, and its first partial film sets it. The
// render node is one of 4, and each of its partial films costs 0.3 s from grant
// to fold. T becomes 12 s after the first one, and stays there.
TEST_F(FilmIntervalTest, FilmsOfAFewTenthsAmongFourRenderNodesSettleAtTwelve) {
  const auto owned = scripted::RowRun(1000, kImageTiles);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto first = scripted::RowNode(run, kImageTiles, "render-01");
  const auto second = scripted::RowNode(run, kImageTiles, "render-02");
  const auto third = scripted::RowNode(run, kImageTiles, "render-03");
  const auto fourth = scripted::RowNode(run, kImageTiles, "render-04");

  network::protocol::HandedZone taken = first->AskProduct(0);
  EXPECT_EQ(taken.film_interval, kShortestFilmInterval);
  for (int film = 0; film < 3; ++film) {
    taken = FilmAndAsk(*first, taken, run.clock(), milliseconds(300));
    EXPECT_NEAR(SecondsOf(taken), 12.0, kNear) << film;
  }
}

// T never falls below 1 s. One render node whose partial films cost 5 ms would
// need a T of only 0.05 s. It stays at 1 s.
TEST_F(FilmIntervalTest, FilmsOfAFewMillisecondsStayAtOneSecond) {
  const auto owned = scripted::RowRun(1000, kImageTiles);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto node = scripted::RowNode(run, kImageTiles, "render-01");

  network::protocol::HandedZone taken = node->AskProduct(0);
  for (int film = 0; film < 3; ++film) {
    taken = FilmAndAsk(*node, taken, run.clock(), milliseconds(5));
    EXPECT_EQ(taken.film_interval, kShortestFilmInterval) << film;
  }
}

// T never rises above 60 s, and a run with a T held there ends with a hint. One
// render node's partial films cost 7 s each, so it would need T = 70 s. The
// coordinator node holds T at 60 s. The image is 65 image tiles, so the render
// node gets two zones: 64 image tiles, then the last one. The frame's figures
// give the mean T of the two zones, 1 s and 60 s.
//
// The hint film-interval says what took the time: receiving the partial films,
// and not folding them. The clock moves while a partial film is on its way, and
// stands still while it folds. The run has one frame, so the hint advises fewer
// render nodes.
TEST_F(FilmIntervalTest, FilmsBeyondTheBudgetAreHeldAtSixtyWithAHint) {
  const auto owned = scripted::RowRun(4, 65);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto node = scripted::RowNode(run, 65, "render-01");

  network::protocol::HandedZone taken = node->AskProduct(0);
  EXPECT_EQ(scripted::TilesOf(taken), (scripted::ImageTiles{0, 64}));
  EXPECT_EQ(taken.film_interval, kShortestFilmInterval);
  node->SendFilmCosting(0, taken.passes, run.clock(), milliseconds(7000));
  taken = node->AskProduct(0);
  EXPECT_EQ(scripted::TilesOf(taken), (scripted::ImageTiles{64, 65}));
  EXPECT_EQ(taken.film_interval, kLongestFilmInterval);
  node->SendFilmCosting(0, taken.passes, run.clock(), milliseconds(7000));
  EXPECT_TRUE(node->NextZone().IsEmpty());
  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.render_nodes.size(), 1U);
  const NodeMeasures& measures = report.render_nodes.front().measures;
  ASSERT_TRUE(measures.film_interval.has_value());
  EXPECT_NEAR(measures.film_interval->count(), (1.0 + 60.0) / 2.0, kNear);
  ASSERT_TRUE(measures.film_cost.has_value());
  EXPECT_NEAR(measures.film_cost->count(), 7.0, kNear);
  ASSERT_TRUE(measures.film_interval_held.has_value());
  EXPECT_NEAR(measures.film_interval_held->wanted.count(), 70.0, kNear);

  const auto hint = std::ranges::find(report.hints, "film-interval",
                                      &contract::metric::Hint::rule);
  ASSERT_NE(hint, report.hints.end());
  EXPECT_EQ(hint->render_node, base::identity::HostName("render-01"));
  EXPECT_TRUE(hint->finding.contains("receiving them:")) << hint->finding;
  EXPECT_TRUE(hint->remedy.starts_with("Join fewer render nodes"))
      << hint->remedy;
}

// A T held by the last partial film still gives the hint. The render node sends
// one partial film, which holds every pass of the frame and costs 7 s. The
// coordinator node holds T at 60 s, though no zone follows to carry it. The
// frame's figures still report it.
TEST_F(FilmIntervalTest, ALastFilmBeyondTheBudgetStillEndsWithTheHint) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode node(run, 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const network::protocol::HandedZone taken = node.AskProduct(0);
  ASSERT_EQ(taken.passes.first.Value(), 0U);
  ASSERT_EQ(taken.passes.end.Value(), 2U);
  node.SendFilmCosting(0, taken.passes, run.clock(), milliseconds(7000));
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.render_nodes.size(), 1U);
  const NodeMeasures& measures = report.render_nodes.front().measures;
  ASSERT_TRUE(measures.film_interval_held.has_value());
  EXPECT_NEAR(measures.film_interval_held->wanted.count(), 70.0, kNear);
  EXPECT_NE(std::ranges::find(report.hints, "film-interval",
                              &contract::metric::Hint::rule),
            report.hints.end());
}

// The coordinator node chooses T again as render nodes join and leave. A render
// node alone, whose partial film cost 0.3 s, gets T = 3 s. When a second render
// node joins, N doubles, and so does T. When the second one leaves, T is 3 s
// again.
TEST_F(FilmIntervalTest, TIsChosenAgainAsRenderNodesJoinAndLeave) {
  const auto owned = scripted::RowRun(1000, kImageTiles);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto first = scripted::RowNode(run, kImageTiles, "render-01");
  network::protocol::HandedZone taken = first->AskProduct(0);
  taken = FilmAndAsk(*first, taken, run.clock(), milliseconds(300));
  EXPECT_NEAR(SecondsOf(taken), 3.0, kNear);

  // No partial film comes between. The join and the leave alone change T.
  const auto second = scripted::RowNode(run, kImageTiles, "render-02");
  EXPECT_NEAR(SecondsOf(first->AskProduct(0)), 6.0, kNear);

  second->Leave("asked to stop");
  // The coordinator node closes the connection of a render node that left.
  EXPECT_EQ(second->Next().kind, MessageKind::kNone);
  EXPECT_NEAR(SecondsOf(first->AskProduct(0)), 3.0, kNear);
}

}  // namespace
}  // namespace umbra::coordinator::run
