// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a coordinator (include/umbra/coordinator/coordinator.h)
// survives the render nodes it loses, and those that leave, against render
// nodes the test plays by hand over an InMemoryNetwork, with a clock the
// test steps (tests/coordinator/fake_render_node.h).
//
// A render node lost takes with it only the passes it held, handed to it
// and in no film folded: they go to the next block asked for, before any
// new pass, whether it was lost in the middle of a film, of a block, or
// between two films, so that every pass is folded exactly once and the run
// ends on the others. One that leaves sends its films first, and returns
// only what no film holds. One that is heard but sends no film for
// max(3·T, 3 passes at its rate) is lost, 3·T doubled for each lost so
// before it has a rate; one silent for 5 s too. Once the
// last render node is gone, the run waits for another with a cluster, and
// fails without.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/json/json.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::coordinator::scripted::Passes;
using ::umbra::delegate::StageRender;

class LossesTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Has `node`, the only render node left, render every pass of frame 0
// still to hand out of a product of `samples` passes, `folded` of which
// are folded: asks for a block, sends its film, and so on, until every
// pass is folded and it is told that none is left; then the run ends.
// Gives the blocks it got, in order.
std::vector<Passes> RenderTheRest(FakeRenderNode& node, std::uint32_t samples,
                                  std::uint32_t folded) {
  std::vector<Passes> blocks;
  while (folded < samples) {
    const Passes block = node.Ask(0);
    if (block.first >= block.second) {
      ADD_FAILURE() << "an empty block with passes left";
      break;
    }
    blocks.push_back(block);
    node.SendFilm(0, block.first, block.second);
    folded += block.second - block.first;
  }
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  return blocks;
}

// Expects `figures` to hold one product frame of `samples` passes, each
// folded exactly once.
void ExpectFoldedOnce(const RunFigures& figures, std::uint32_t samples) {
  ASSERT_EQ(figures.products.size(), 1U);
  EXPECT_EQ(figures.products.front().folded,
            device::PassRanges({{.first = 0, .end = samples}}));
  EXPECT_EQ(figures.products.front().passes_folded, samples);
}

// Two render nodes; the first is lost once the header of its film is in:
// the film is discarded, and its pass answers the second's next request,
// which waits for it, every pass being handed out.
TEST_F(LossesTest, ARenderNodeLostMidFilmReturnsTheFilmsPasses) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 1, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  lost.SendFilmHead(0, 0, 1);
  lost.Vanish();
  other.SendFilm(0, 1, 2);
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{0, 1}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_FALSE(figures->render_nodes.at(0).gone.empty());
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// The first render node, of 2 devices, sends a film of the first pass of
// its block of 2, then is lost: only the second pass returns.
TEST_F(LossesTest, ARenderNodeLostMidBlockReturnsThePassesItSentNoFilmOf) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 2, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{2, 3}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  other.SendFilm(0, 2, 3);
  const std::vector<Passes> blocks = RenderTheRest(other, 3, 2);
  EXPECT_EQ(blocks, (std::vector<Passes>{{1, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 3);
}

// A render node lost mid-frame sends no figures of it: its entry in the
// frame's report, and in its line of stats.jsonl, says it was lost and
// holds what the coordinator measured alone: the passes folded from its
// films, the bytes it sent, the passes that returned, and why. The other
// render node's carries the figures it sent as the run ended.
TEST_F(LossesTest, ALostRenderNodesEntryHoldsTheCoordinatorsMeasuresOnly) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 2, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{2, 3}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  other.SendFilm(0, 2, 3);
  RenderTheRest(other, 3, 2);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  const FrameReport& report = figures->frames.front();
  ASSERT_EQ(report.render_nodes.size(), 2U);

  const RenderNodeFrame& gone = report.render_nodes.at(0);
  EXPECT_EQ(gone.host, "render-01");
  EXPECT_EQ(gone.lost, RenderNodeFrame::Lost::kYes);
  EXPECT_FALSE(gone.figures.has_value());
  EXPECT_EQ(gone.measures.passes, 1U);
  EXPECT_EQ(gone.measures.films, 1U);
  EXPECT_EQ(gone.measures.passes_returned, 1U);
  EXPECT_GT(gone.measures.received_bytes, 0U);
  const auto line = ext::json::Serialize(RenderNodeOf(gone));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("lost":true)"), std::string::npos) << *line;
  EXPECT_NE(line->find(R"("passes":1,)"), std::string::npos) << *line;
  EXPECT_NE(line->find(R"("passes_returned":1)"), std::string::npos) << *line;
  EXPECT_NE(line->find(R"("reason":)"), std::string::npos) << *line;
  EXPECT_EQ(line->find("sync"), std::string::npos) << *line;
  EXPECT_EQ(line->find("devices"), std::string::npos) << *line;

  const RenderNodeFrame& stayed = report.render_nodes.at(1);
  EXPECT_EQ(stayed.lost, RenderNodeFrame::Lost::kNo);
  EXPECT_TRUE(stayed.gone.empty());
  ASSERT_TRUE(stayed.figures.has_value());
  EXPECT_EQ(stayed.figures->frame, 0U);
  EXPECT_EQ(stayed.measures.passes, 2U);
  const auto kept = ext::json::Serialize(RenderNodeOf(stayed));
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept->find("lost"), std::string::npos) << *kept;
  EXPECT_NE(kept->find(R"("sync":)"), std::string::npos) << *kept;
  EXPECT_NE(kept->find(R"("devices":[{"name":"cpu0")"), std::string::npos)
      << *kept;
}

// The first render node sends a film of its whole block, then is lost: it
// held nothing, so nothing returns, and the second renders the rest.
TEST_F(LossesTest, ARenderNodeLostBetweenFilmsReturnsNothing) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 1, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 1}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{1, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A request that waits, every pass handed out, is answered by the passes
// a render node lost returns.
TEST_F(LossesTest, PassesReturnedAnswerARequestThatWaits) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode lost(run.network(), 2, 0, "render-01");
  FakeRenderNode other(run.network(), 2, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  other.AskOnly(0);
  EXPECT_TRUE(other.StaysQuiet());
  lost.Vanish();
  const device::PassBatch returned = other.NextBlock();
  EXPECT_EQ((Passes{returned.first, returned.end}), (Passes{0, 2}));
  other.SendFilm(0, 0, 2);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A render node of 2 devices sends a film of the pass its devices
// rendered, then leaves: the pass no film holds returns, and the other
// render node renders it.
TEST_F(LossesTest, ALeaveReturnsOnlyWhatNoFilmHolds) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode leaving(run.network(), 2, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(leaving.Join().has_value());
  ASSERT_EQ(leaving.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(leaving.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{2, 3}));
  leaving.SendFilm(0, 0, 1);
  leaving.Leave("it was asked to stop");
  EXPECT_EQ(leaving.Next().kind, MessageKind::kNone);
  other.SendFilm(0, 2, 3);
  const std::vector<Passes> blocks = RenderTheRest(other, 3, 2);
  EXPECT_EQ(blocks, (std::vector<Passes>{{1, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 3);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(0).gone, "left: it was asked to stop");
}

// A render node whose device failed leaves with the error, which the run
// survives.
TEST_F(LossesTest, ARenderNodeLeavingForAFailedDeviceIsNoFailure) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode failing(run.network(), 1, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(failing.Join().has_value());
  ASSERT_EQ(failing.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(failing.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  failing.Leave("it failed to render frame 0", "cpu0: out of luck");
  other.SendFilm(0, 1, 2);
  EXPECT_EQ(RenderTheRest(other, 2, 1), (std::vector<Passes>{{0, 1}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  EXPECT_EQ(figures->render_nodes.at(0).gone,
            "left: it failed to render frame 0: cpu0: out of luck");
}

// A render node heartbeats, but sends no film for longer than 3·T, its
// rate being 1 pass a second: it is lost, and its pass returns.
TEST_F(LossesTest, ARenderNodeHeardThatSendsNoFilmIsLost) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode hung(run.network(), 1, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(hung.Join().has_value());
  ASSERT_EQ(hung.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(hung.Ask(0), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  hung.SendFilm(0, 0, 1);
  EXPECT_EQ(hung.Ask(0), (Passes{1, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{2, 3}));
  other.SendFilm(0, 2, 3);
  // Within 3·T: still in the run.
  for (int second = 0; second < 2; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    hung.Beat(0);
    other.Beat(0);
  }
  EXPECT_TRUE(hung.StaysQuiet());
  // Beyond it: lost, though heard 1.5 s ago. It sends nothing more: the
  // coordinator may lose it, and close its connection, as soon as the
  // clock moves.
  run.clock().Advance(std::chrono::milliseconds(1500));
  other.Beat(0);
  EXPECT_EQ(hung.Next().kind, MessageKind::kNone);
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  other.SendFilm(0, 1, 2);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 3);
}

// A render node that has sent no film yet, so has no rate, is lost all
// the same once it holds passes and sends no film for longer than 3·T,
// though it heartbeats: its passes return.
TEST_F(LossesTest, ARenderNodeHeardThatSendsNoFirstFilmIsLost) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode hung(run.network(), 1, 0, "render-01");
  FakeRenderNode other(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(hung.Join().has_value());
  ASSERT_EQ(hung.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(hung.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  other.SendFilm(0, 1, 2);
  // Within 3·T: still in the run.
  for (int second = 0; second < 3; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    hung.Beat(0);
    other.Beat(0);
  }
  EXPECT_TRUE(hung.StaysQuiet());
  // Beyond it: lost, though heard a moment ago.
  run.clock().Advance(std::chrono::milliseconds(500));
  other.Beat(0);
  EXPECT_EQ(hung.Next().kind, MessageKind::kNone);
  EXPECT_EQ(other.Ask(0), (Passes{0, 1}));
  other.SendFilm(0, 0, 1);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A first pass longer than 3·T is no hang: each render node lost for
// sending no film of it with no rate doubles what the next is allowed,
// 6·T, then 12·T, so that one renders it and the run ends, where 3·T alone
// would lose every render node handed it.
TEST_F(LossesTest, EachRenderNodeLostWithNoRateDoublesWhatTheNextIsAllowed) {
  CoordinatorRun run(1, 1, std::chrono::milliseconds(1000), Cluster::kYes);
  // Has `node` hold the only pass and heartbeat for `seconds` seconds.
  const auto hold = [&run](FakeRenderNode& node, int seconds) {
    for (int second = 0; second < seconds; ++second) {
      run.clock().Advance(std::chrono::milliseconds(1000));
      node.Beat(0);
    }
  };

  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));
  hold(first, 3);
  EXPECT_TRUE(first.StaysQuiet());
  run.clock().Advance(std::chrono::milliseconds(500));
  EXPECT_EQ(first.Next().kind, MessageKind::kNone);

  // Allowed 6·T: still in the run beyond 3·T, lost beyond 6·T.
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(second.Join().has_value());
  ASSERT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(second.Ask(0), (Passes{0, 1}));
  hold(second, 6);
  EXPECT_TRUE(second.StaysQuiet());
  run.clock().Advance(std::chrono::milliseconds(500));
  EXPECT_EQ(second.Next().kind, MessageKind::kNone);

  // Allowed 12·T: its film after 11·T folds, and the run ends.
  FakeRenderNode third(run.network(), 1, 0, "render-03");
  ASSERT_TRUE(third.Join().has_value());
  ASSERT_EQ(third.AwaitFrame(), 0U);
  EXPECT_EQ(third.Ask(0), (Passes{0, 1}));
  hold(third, 11);
  EXPECT_TRUE(third.StaysQuiet());
  third.SendFilm(0, 0, 1);
  EXPECT_TRUE(third.NextBlock().IsEmpty());
  EXPECT_EQ(third.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 1);
  ASSERT_EQ(figures->render_nodes.size(), 3U);
  EXPECT_FALSE(figures->render_nodes.at(0).gone.empty());
  EXPECT_FALSE(figures->render_nodes.at(1).gone.empty());
  EXPECT_TRUE(figures->render_nodes.at(2).gone.empty());
}

// Without a cluster, losing the last render node fails the run, naming
// it: here, silent for 5 s while it holds a pass, which a round of the
// coordinator may find first as no film for over 3·T.
TEST_F(LossesTest, TheLastRenderNodeLostWithoutAClusterFailsTheRun) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode silent(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(silent.Join().has_value());
  ASSERT_EQ(silent.AwaitFrame(), 0U);
  EXPECT_EQ(silent.Ask(0), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(6000));

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), core::ErrorCode::kUnavailable);
  EXPECT_NE(figures.error().message().find("render node 1 (render-01)"),
            std::string::npos)
      << figures.error().message();
  const std::string_view message = figures.error().message();
  EXPECT_TRUE(message.find("sent nothing") != std::string::npos ||
              message.find("sent no film") != std::string::npos)
      << message;
}

// With a cluster, the run waits for a render node once it has lost the
// last, and the next to join renders what was returned.
TEST_F(LossesTest, TheLastRenderNodeLostWithAClusterTheRunWaitsForAnother) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000), Cluster::kYes);
  FakeRenderNode lost(run.network(), 2, 0, "render-01");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  lost.Vanish();

  FakeRenderNode next(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(next.Join().has_value());
  ASSERT_EQ(next.AwaitFrame(), 0U);
  EXPECT_EQ(next.Ask(0), (Passes{0, 1}));
  next.SendFilm(0, 0, 1);
  RenderTheRest(next, 2, 1);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// The coordinator sends each render node a heartbeat every second.
TEST_F(LossesTest, TheCoordinatorSendsAHeartbeatEverySecond) {
  CoordinatorRun run(2, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  run.clock().Advance(std::chrono::milliseconds(1000));
  EXPECT_EQ(node.NextAny().kind, MessageKind::kHeartbeat);
  // The last render node lost, the run ends.
  node.Vanish();
  EXPECT_FALSE(run.Result().has_value());
}

}  // namespace
}  // namespace umbra::coordinator
