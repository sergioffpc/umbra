// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a coordinator chooses each render node's film interval T
// (include/umbra/coordinator/film_interval.h): T = N·C/f, the shortest that
// keeps the films of N render nodes, each of cost C, within the share f of
// the coordinator's time, from 1 s to 60 s.
//
// The rule alone first, on figures given by hand. Then the coordinator's
// choice, against render nodes the test plays by hand over an
// InMemoryNetwork, with a clock the test steps
// (tests/coordinator/fake_render_node.h): a film's cost is the time of the
// coordinator's clock from its grant to its fold, so the test moves the
// clock on between the grant and the film it sends, and reads T in the
// next block, which carries it. A render node's first block is of 1 s; its
// first film sets its T; and T follows the render nodes that join and
// leave, since N counts them.

#include "umbra/coordinator/film_interval.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/hints.h"

namespace umbra::coordinator {
namespace {

using std::chrono::duration;
using std::chrono::milliseconds;
using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::delegate::StageRender;

// How near a T read back must be to the one the test computed: the
// rule's arithmetic rounds in the last bits of a double.
constexpr double kNear = 1e-9;

class FilmIntervalTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// 4 render nodes of 0.3 s films within 10%: T = 4 × 0.3 s / 0.1 = 12 s;
// a few milliseconds stay at 1 s; more than 6 s for one render node
// would need over 60 s, and is held there.
TEST_F(FilmIntervalTest, TheRuleKeepsTheFilmsWithinTheBudget) {
  const FilmInterval twelve = FilmIntervalOf(duration<double>(0.3), 4);
  EXPECT_NEAR(twelve.interval.count(), 12.0, kNear);
  EXPECT_NEAR(twelve.wanted.count(), 12.0, kNear);
  EXPECT_EQ(twelve.render_nodes, 4U);
  EXPECT_FALSE(twelve.IsHeld());

  const FilmInterval fast = FilmIntervalOf(duration<double>(0.004), 4);
  EXPECT_EQ(fast.interval, kShortestFilmInterval);
  EXPECT_FALSE(fast.IsHeld());

  const FilmInterval slow = FilmIntervalOf(duration<double>(7.0), 1);
  EXPECT_EQ(slow.interval, kLongestFilmInterval);
  EXPECT_NEAR(slow.wanted.count(), 70.0, kNear);
  EXPECT_TRUE(slow.IsHeld());
}

// A render node's cost sums its products'; each is smoothed, the first
// film setting it and a later one moving it by a quarter of the way.
TEST_F(FilmIntervalTest, TheCostSumsTheSmoothedCostOfEachProduct) {
  FilmCosts costs;
  EXPECT_FALSE(costs.PerInterval().has_value());
  costs.Add(0, duration<double>(0.4));
  costs.Add(1, duration<double>(0.2));
  ASSERT_TRUE(costs.PerInterval().has_value());
  EXPECT_NEAR(costs.PerInterval()->count(), 0.6, kNear);
  costs.Add(0, duration<double>(0.8));
  EXPECT_NEAR(costs.PerInterval()->count(), 0.5 + 0.2, kNear);
}

// A render node among 4 whose films cost the coordinator 0.3 s each, from
// their grant to their fold, starts at 1 s, and settles at 12 s from its
// first film on.
TEST_F(FilmIntervalTest, FilmsOfAFewTenthsAmongFourRenderNodesSettleAtTwelve) {
  CoordinatorRun run(1000, 1);
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  FakeRenderNode third(run.network(), 1, 0, "render-03");
  FakeRenderNode fourth(run.network(), 1, 0, "render-04");
  for (FakeRenderNode* const node : {&first, &second, &third, &fourth}) {
    ASSERT_TRUE(node->Join().has_value());
    ASSERT_EQ(node->AwaitFrame(), 0U);
  }

  remote::PassBlock block = first.AskProduct(0);
  EXPECT_EQ(block.film_interval, kShortestFilmInterval);
  for (int film = 0; film < 3; ++film) {
    first.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                          milliseconds(300));
    block = first.AskProduct(0);
    EXPECT_NEAR(block.film_interval.count(), 12.0, kNear) << film;
  }
}

// Films of a few milliseconds want a T of a fraction of a second: the
// render node stays at the shortest, 1 s.
TEST_F(FilmIntervalTest, FilmsOfAFewMillisecondsStayAtOneSecond) {
  CoordinatorRun run(1000, 1);
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  remote::PassBlock block = node.AskProduct(0);
  for (int film = 0; film < 3; ++film) {
    node.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                         milliseconds(5));
    block = node.AskProduct(0);
    EXPECT_EQ(block.film_interval, kShortestFilmInterval) << film;
  }
}

// One render node whose films cost 7 s would need T = 70 s: it is held at
// 60 s, which its frame's figures say, and the run ends with the
// film-interval hint, about receiving the films, since the clock moved
// while the film was on its way and none while it folded, and, for a run
// of one frame, with fewer render nodes as its remedy.
TEST_F(FilmIntervalTest, FilmsBeyondTheBudgetAreHeldAtSixtyWithAHint) {
  CoordinatorRun run(4, 1);
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  remote::PassBlock block = node.AskProduct(0);
  EXPECT_EQ(block.film_interval, kShortestFilmInterval);
  node.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                       milliseconds(7000));
  block = node.AskProduct(0);
  EXPECT_EQ(block.film_interval, kLongestFilmInterval);
  node.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                       milliseconds(7000));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.render_nodes.size(), 1U);
  const NodeMeasures& measures = report.render_nodes.front().measures;
  ASSERT_TRUE(measures.film_interval_seconds.has_value());
  EXPECT_NEAR(*measures.film_interval_seconds, (1.0 + 60.0) / 2.0, kNear);
  ASSERT_TRUE(measures.film_seconds.has_value());
  EXPECT_NEAR(*measures.film_seconds, 7.0, kNear);
  ASSERT_TRUE(measures.film_interval_held.has_value());
  EXPECT_NEAR(measures.film_interval_held->wanted.count(), 70.0, kNear);

  const auto hint =
      std::ranges::find(report.hints, "film-interval", &render::Hint::rule);
  ASSERT_NE(hint, report.hints.end());
  EXPECT_EQ(hint->render_node, "render-01");
  EXPECT_TRUE(hint->finding.contains("receiving them:")) << hint->finding;
  EXPECT_TRUE(hint->remedy.starts_with("Join fewer render nodes"))
      << hint->remedy;
}

// A render node whose one film holds every pass of the frame, and costs
// 7 s, is held at 60 s by it, though no block follows to carry that T: the
// frame's figures still say so, and the run ends with the hint.
TEST_F(FilmIntervalTest, ALastFilmBeyondTheBudgetStillEndsWithTheHint) {
  CoordinatorRun run(2, 1);
  FakeRenderNode node(run.network(), 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  const remote::PassBlock block = node.AskProduct(0);
  ASSERT_EQ(block.passes.first, 0U);
  ASSERT_EQ(block.passes.end, 2U);
  node.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                       milliseconds(7000));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.render_nodes.size(), 1U);
  const NodeMeasures& measures = report.render_nodes.front().measures;
  ASSERT_TRUE(measures.film_interval_held.has_value());
  EXPECT_NEAR(measures.film_interval_held->wanted.count(), 70.0, kNear);
  EXPECT_NE(
      std::ranges::find(report.hints, "film-interval", &render::Hint::rule),
      report.hints.end());
}

// A render node alone, of 0.3 s films, takes T = 3 s; as a second joins,
// N doubles, and so does its T; as that one leaves, its T is 3 s again.
TEST_F(FilmIntervalTest, TIsChosenAgainAsRenderNodesJoinAndLeave) {
  CoordinatorRun run(1000, 1);
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  remote::PassBlock block = first.AskProduct(0);
  first.SendFilmCosting(0, block.passes.first, block.passes.end, run.clock(),
                        milliseconds(300));
  block = first.AskProduct(0);
  EXPECT_NEAR(block.film_interval.count(), 3.0, kNear);

  // No film comes between: the join and the leave alone choose T again.
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(second.Join().has_value());
  ASSERT_EQ(second.AwaitFrame(), 0U);
  EXPECT_NEAR(first.AskProduct(0).film_interval.count(), 6.0, kNear);

  second.Leave("asked to stop");
  // The coordinator closes the connection of a render node that left.
  EXPECT_EQ(second.Next().kind, MessageKind::kNone);
  EXPECT_NEAR(first.AskProduct(0).film_interval.count(), 3.0, kNear);
}

}  // namespace
}  // namespace umbra::coordinator
