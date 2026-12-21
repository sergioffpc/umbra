// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) survives the render nodes
// it loses and the render nodes that leave. The test plays render nodes by hand
// over an InMemoryNetwork, with a clock that the test steps
// (tests/coordinator/run/fake_render_node.h). The tests check these properties:
//
// 1. A lost render node takes with it only the passes it holds. Those are
//    the passes handed to it that no folded partial film holds.
// 2. Those passes go to the next block asked for, before any new pass. The
//    render node may be lost in the middle of a partial film, in the middle
//    of a block, or between two partial films. Every pass folds exactly
//    once, and the run ends on the other render nodes.
// 3. A render node that leaves sends its partial films first. It returns
//    only the passes that no partial film holds.
// 4. A render node silent for 5 s is lost, joining or accepted. The
//    coordinator node waits for a render node it hears, however long it goes
//    without a partial film.
// 5. A render node is lost, as if its connection closes, when its message
//    does not decode, or its partial film does not fit or holds a pass it
//    does not hold. The run goes on, and the other render nodes keep their
//    passes.
// 6. Once the last render node is gone, a run with a cluster waits for
//    another. A run without a cluster fails.
// 7. A render node whose device fails returns the passes the device lost,
//    and stays in the run. Those passes go to the next block asked for. A
//    render node that says it lost passes of the film it is sending is
//    lost.
// 8. A render node that stops reading is lost once a send to it makes no
//    progress for 5 s. The sends to the other render nodes go on meanwhile,
//    and their heartbeats keep coming every second.
// 9. A render node that connects and reads nothing holds up no other render
//    node. The run's send to it stalls on its own outbox, and the others
//    join and render.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::kPatience;
using ::umbra::coordinator::run::scripted::kQuiet;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

class LossesTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// Has `node`, the only render node left, render the rest of frame 0. The
// one product has `samples` passes, and `folded` of them are folded. The
// render node repeats two steps until every pass is folded:
//
// 1. It asks for a block.
// 2. It sends a partial film of the block.
//
// The coordinator node then tells the render node that no pass is left, and the
// run ends. Returns the blocks the render node gets, in order.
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

// Expects `figures` to hold one product frame of `samples` passes, with
// each pass folded exactly once.
void ExpectFoldedOnce(const RunFigures& figures, std::uint32_t samples) {
  ASSERT_EQ(figures.products.size(), 1U);
  EXPECT_EQ(figures.products.front().folded,
            contract::film::PassRanges({BatchOf(0, samples)}));
  EXPECT_EQ(figures.products.front().passes_folded.Value(), samples);
}

// A render node lost mid-film returns the partial film's passes. The
// first of two render nodes is lost after the header of its partial film
// arrives. The coordinator node discards the partial film. Every pass is handed
// out, so the second render node's next request waits. The lost pass
// answers it.
TEST_F(LossesTest, ARenderNodeLostMidFilmReturnsTheFilmsPasses) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode lost(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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

// A message that does not decode loses its render node. The first of two
// render nodes holds a pass, and sends a kCommitted that does not decode.
// The coordinator node loses it and closes its connection. Its pass answers the
// second render node's next request, which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAMalformedMessageIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode malformed(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(malformed.Join().has_value());
  ASSERT_EQ(malformed.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(malformed.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  const std::array<std::byte, 1> garbage{std::byte{0xFF}};
  malformed.SendRaw(MessageKind::kCommitted, garbage);
  EXPECT_EQ(malformed.Next().kind, MessageKind::kNone);
  other.SendFilm(0, 1, 2);
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{0, 1}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("malformed"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A partial film that does not fit loses its render node. The first of two
// render nodes sends the header of its partial film of a pass. Then it
// sends a chunk of more floats than the partial film holds. The coordinator
// node loses the render node and discards the partial film. The pass answers
// the second render node's next request, which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAChunkBeyondItsFilmIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode beyond(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(beyond.Join().has_value());
  ASSERT_EQ(beyond.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(beyond.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  beyond.SendFilmHead(0, 0, 1);
  beyond.SendChunk(0, scripted::kFloats + 1);
  EXPECT_EQ(beyond.Next().kind, MessageKind::kNone);
  other.SendFilm(0, 1, 2);
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{0, 1}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("beyond"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A partial film of a pass its render node does not hold loses that render
// node alone. The first of two render nodes holds pass 0, and the second
// holds pass 1. The first sends the header of a partial film of pass 1.
// The coordinator node refuses it, and loses the first render node. The second
// render node's partial film of pass 1 folds. Pass 0 answers its next request,
// which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAFilmOfPassesItDoesNotHoldIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode taker(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(taker.Join().has_value());
  ASSERT_EQ(taker.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(taker.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  taker.SendFilmHead(0, 1, 2);
  EXPECT_EQ(taker.Next().kind, MessageKind::kNone);
  other.SendFilm(0, 1, 2);
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{0, 1}}));
  // A coordinator node that folds the film waits for the first render node
  // to fold pass 0. Its loss ends the run instead of the test's patience.
  taker.Vanish();

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("does not hold"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node that says it lost passes of the film it is sending is lost
// alone. Those passes fold with the film, so none of them returns to be
// handed out again. The first of two render nodes sends the header of a
// partial film of pass 0, then says a device lost pass 0. The coordinator
// node loses it and discards the film. The second render node's partial
// film of pass 1 folds. Pass 0 answers its next request.
TEST_F(LossesTest, ARenderNodeThatLosesPassesOfItsArrivingFilmIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode loser(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(loser.Join().has_value());
  ASSERT_EQ(loser.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(loser.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  loser.SendFilmHead(0, 0, 1);
  loser.Lose(0, contract::film::PassRanges{BatchOf(0, 1)}, 0);
  EXPECT_EQ(loser.Next().kind, MessageKind::kNone);
  other.SendFilm(0, 1, 2);
  const std::vector<Passes> blocks = RenderTheRest(other, 2, 1);
  EXPECT_EQ(blocks, (std::vector<Passes>{{0, 1}}));
  // A coordinator node that keeps the film waits for its last chunk. The
  // first render node's loss ends the run instead of the test's patience.
  loser.Vanish();

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("arriving"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node lost mid-block returns only the passes no partial film
// holds. The first render node has 2 devices. It sends a partial film of
// the first pass of its block of 2, then is lost. Only the second pass
// returns.
TEST_F(LossesTest, ARenderNodeLostMidBlockReturnsThePassesItSentNoFilmOf) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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

// A lost render node's entry holds only what the coordinator node measures. The
// render node is lost mid-frame and sends no figures of the frame. Its
// entry in the frame's report, and in stats.<frame>.json, says it is lost.
// The entry holds these measures of the coordinator node:
//
// - the passes folded from its partial films;
// - the bytes it sends;
// - the passes that return;
// - why it is lost.
//
// The other render node's entry carries the figures it sends as the run
// ends.
TEST_F(LossesTest, ALostRenderNodesEntryHoldsTheCoordinatorNodesMeasuresOnly) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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
  EXPECT_EQ(gone.host, base::identity::HostName("render-01"));
  EXPECT_EQ(gone.lost, RenderNodeFrame::Lost::kYes);
  EXPECT_FALSE(gone.figures.has_value());
  EXPECT_EQ(gone.measures.passes.Value(), 1U);
  EXPECT_EQ(gone.measures.films.Value(), 1U);
  EXPECT_EQ(gone.measures.passes_returned.Value(), 1U);
  EXPECT_GT(gone.measures.received_bytes, base::quantity::Bytes());
  const auto line = base::bridge::json::Serialize(RenderNodeOf(gone));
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
  EXPECT_EQ(stayed.figures->frame.Value(), 0U);
  EXPECT_EQ(stayed.measures.passes.Value(), 2U);
  const auto kept = base::bridge::json::Serialize(RenderNodeOf(stayed));
  ASSERT_TRUE(kept.has_value());
  EXPECT_EQ(kept->find("lost"), std::string::npos) << *kept;
  EXPECT_NE(kept->find(R"("sync":)"), std::string::npos) << *kept;
  EXPECT_NE(kept->find(R"("devices":[{"name":"cpu0")"), std::string::npos)
      << *kept;
}

// A render node lost between partial films returns nothing. The first
// render node sends a partial film of its whole block, then is lost. It
// holds nothing, so nothing returns. The second render node renders the
// rest.
TEST_F(LossesTest, ARenderNodeLostBetweenFilmsReturnsNothing) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode lost(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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

// A request that waits, with every pass handed out, gets the passes that a
// lost render node returns.
TEST_F(LossesTest, PassesReturnedAnswerARequestThatWaits) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 2, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  other.AskOnly(0);
  EXPECT_TRUE(other.StaysQuiet());
  lost.Vanish();
  const contract::film::PassBatch returned = other.NextBlock();
  EXPECT_EQ((Passes{returned.first.Value(), returned.end.Value()}),
            (Passes{0, 2}));
  other.SendFilm(0, 0, 2);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A render node that leaves returns only the passes no partial film holds.
// The render node has 2 devices. It sends a partial film of the pass its
// devices render, then leaves. The pass that no partial film holds returns,
// and the other render node renders it.
TEST_F(LossesTest, ALeaveReturnsOnlyWhatNoFilmHolds) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode leaving(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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

// A render node whose device fails returns the passes the device lost, and
// renders on. The render node has 2 devices, and holds passes 0 and 1. It
// sends a film of pass 0. Then the device of pass 1 fails, and the render
// node returns pass 1. Pass 1 goes first in the render node's next block.
// A loss of passes it does not hold returns nothing.
TEST_F(LossesTest, ARenderNodeReturnsThePassesItsFailedDeviceLost) {
  CoordinatorNodeRun run(4, 1);
  FakeRenderNode node(run, 2, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  EXPECT_EQ(node.Ask(0), (Passes{0, 2}));
  node.SendFilm(0, 0, 1);
  node.Lose(0, contract::film::PassRanges{BatchOf(0, 2)}, 1);
  const std::vector<Passes> blocks = RenderTheRest(node, 4, 1);
  ASSERT_FALSE(blocks.empty());
  EXPECT_EQ(blocks.front().first, 1U);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 4);
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const RenderNodeFrame& stayed = figures->frames.front().render_nodes.front();
  EXPECT_EQ(stayed.lost, RenderNodeFrame::Lost::kNo);
  EXPECT_TRUE(stayed.gone.empty());
  EXPECT_EQ(stayed.measures.passes_returned.Value(), 1U);
}

// A render node whose device fails leaves with the error. The run survives
// the error.
TEST_F(LossesTest, ARenderNodeLeavingForAFailedDeviceIsNoFailure) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode failing(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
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

// The coordinator node waits for a render node it hears, however long it goes
// without a partial film. The render node's first pass takes a minute, or
// 60·T, with no rate yet. That loses the render node no more than a pass at
// its rate does. Once its partial film folds, the run ends. A render node
// is lost only when its devices fail or it is silent.
TEST_F(LossesTest, ARenderNodeHeardIsWaitedForHoweverLongItsFirstPass) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode slow(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(slow.Join().has_value());
  ASSERT_EQ(slow.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(slow.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(other.Ask(0), (Passes{1, 2}));
  other.SendFilm(0, 1, 2);
  for (int second = 0; second < 60; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    slow.Beat(0);
    other.Beat(0);
  }
  EXPECT_TRUE(slow.StaysQuiet());
  slow.SendFilm(0, 0, 1);
  EXPECT_TRUE(slow.NextBlock().IsEmpty());
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(slow.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.empty());
}

// A joining render node silent for 5 s is lost, as an accepted one is. It
// connects, beats once as it opens its stage, and then hangs. The accepted
// render node's only device sits the frame out. While a render node joins,
// the run waits for it, since its devices may fit the frame. Once the
// joining render node is lost, no device fits, and the run fails.
TEST_F(LossesTest, AJoiningRenderNodeSilentFor5SecondsIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode hung(run, 1, 0, "render-02");
  ASSERT_TRUE(hung.Connect().has_value());
  hung.Beat(0);
  FakeRenderNode unfit(run, 1, 1, "render-01");
  ASSERT_TRUE(unfit.Join().has_value());
  ASSERT_EQ(unfit.AwaitFrame(), 0U);
  EXPECT_FALSE(run.EndsWithin(kQuiet)) << "the run did not wait for the "
                                          "joining render node";

  for (int second = 0; second < 6; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    unfit.Beat(0);
  }
  const bool ended = run.EndsWithin(kPatience);
  if (!ended) {
    // Ends the run, so that the test fails instead of hanging.
    hung.Vanish();
  }
  ASSERT_TRUE(ended) << "the hung render node holds the run";
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kResourceExhausted);
  EXPECT_TRUE(figures.error().message().contains("fits no device"))
      << figures.error().message();
}

// Without a cluster, the render node the run counts on is lost when it hangs
// as it joins, and the run fails. The render node's process still runs, so
// the run's caller says it may still join. But its connection is closed, and
// it cannot join any more.
TEST_F(LossesTest, ARunWithoutAClusterFailsOnceItsJoiningRenderNodeIsLost) {
  std::atomic<Awaited> outlook{Awaited::kMayJoin};
  CoordinatorNodeRun run(2, 1, Cluster::kNo, [&outlook](RunRequest& request) {
    request.awaited = [&outlook] { return outlook.load(); };
  });
  FakeRenderNode hung(run, 1, 0, "render-01");
  ASSERT_TRUE(hung.Connect().has_value());
  hung.Beat(0);
  EXPECT_FALSE(run.EndsWithin(kQuiet)) << "the run did not wait for the "
                                          "joining render node";

  run.clock().Advance(std::chrono::milliseconds(6000));
  const bool ended = run.EndsWithin(kPatience);
  if (!ended) {
    // Ends the run, so that the test fails instead of hanging.
    outlook = Awaited::kGone;
  }
  ASSERT_TRUE(ended) << "the run waits for a render node it lost";
  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
  EXPECT_TRUE(figures.error().message().contains("lost before it joined"))
      << figures.error().message();
}

// Without a cluster, losing the last render node fails the run. The error
// names the render node. Here the render node is silent for 5 s while it
// holds a pass.
TEST_F(LossesTest, TheLastRenderNodeLostWithoutAClusterFailsTheRun) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode silent(run, 1, 0, "render-01");
  ASSERT_TRUE(silent.Join().has_value());
  ASSERT_EQ(silent.AwaitFrame(), 0U);
  EXPECT_EQ(silent.Ask(0), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(6000));

  const auto figures = run.Result();
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
  EXPECT_NE(figures.error().message().find("render node 1 (render-01)"),
            std::string::npos)
      << figures.error().message();
  EXPECT_NE(figures.error().message().find("sent nothing"), std::string::npos)
      << figures.error().message();
}

// With a cluster, the run waits for a render node after it loses the last
// one. The next render node to join renders the returned passes.
TEST_F(LossesTest, TheLastRenderNodeLostWithAClusterTheRunWaitsForAnother) {
  CoordinatorNodeRun run(2, 1, Cluster::kYes);
  FakeRenderNode lost(run, 2, 0, "render-01");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  lost.Vanish();

  FakeRenderNode next(run, 1, 0, "render-02");
  ASSERT_TRUE(next.Join().has_value());
  ASSERT_EQ(next.AwaitFrame(), 0U);
  EXPECT_EQ(next.Ask(0), (Passes{0, 1}));
  next.SendFilm(0, 0, 1);
  RenderTheRest(next, 2, 1);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// The coordinator node sends each render node a heartbeat every second.
TEST_F(LossesTest, TheCoordinatorNodeSendsAHeartbeatEverySecond) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  run.clock().Advance(std::chrono::milliseconds(1000));
  EXPECT_EQ(node.NextAny().kind, MessageKind::kHeartbeat);
  // The run loses its last render node, and ends.
  node.Vanish();
  EXPECT_FALSE(run.Result().has_value());
}

// A send that stalls to one render node delays no message to another. The
// second of two render nodes holds a pass, and then stops reading, while
// its heartbeats still come. Its connection holds two heartbeats, and the
// coordinator node's sends to it then stall. The first render node asks
// for passes while every pass is handed out, and its request waits. Each
// second of the clock, the first render node still receives a heartbeat.
// After 5 s without progress, the coordinator node loses the second render
// node, and the pass it held answers the first one's request.
TEST_F(LossesTest, AStalledSendLosesOnlyItsRenderNode) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode other(run, 1, 0, "render-01");
  FakeRenderNode stalled(run, 1, 0, "render-02");
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);
  run.network().SetRoom(base::quantity::Bytes(
      std::uint64_t{2 * network::transport::kFrameHeaderBytes}));
  ASSERT_TRUE(stalled.Join().has_value());
  ASSERT_EQ(stalled.AwaitFrame(), 0U);
  EXPECT_EQ(other.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(stalled.Ask(0), (Passes{1, 2}));
  other.SendFilm(0, 0, 1);
  other.AskOnly(0);

  // The stalled render node reads nothing from here on.
  std::optional<scripted::Message> answer;
  for (int second = 0; second < 30 && !answer.has_value(); ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    other.Beat(0);
    // Its heartbeat fails once the coordinator node has lost it.
    static_cast<void>(stalled.TryBeat(0));
    scripted::Message next = other.NextAny();
    if (next.kind == MessageKind::kBlock) {
      answer = std::move(next);
      next = other.NextAny();
    }
    ASSERT_EQ(next.kind, MessageKind::kHeartbeat) << "at second " << second;
  }
  ASSERT_TRUE(answer.has_value());
  const auto block = network::protocol::ReadBlock(answer->payload);
  ASSERT_TRUE(block.has_value());
  EXPECT_EQ(block->passes.first.Value(), 1U);
  EXPECT_EQ(block->passes.end.Value(), 2U);
  other.SendFilm(0, 1, 2);
  EXPECT_TRUE(other.NextBlock().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.empty())
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.contains("made no progress"))
      << figures->render_nodes.at(1).gone;
}

// A joining render node that reads nothing holds up no other render node.
// The first render node arrives with room for every message. The second
// arrives with room for less than the run, and reads nothing, so the run's
// send to it stalls. The first one then reads its run, and is accepted. It
// renders the frame while the second's send still stalls. The run's caller says
// a render node may still join, so the run waits for one while none is in
// it.
TEST_F(LossesTest, AJoiningRenderNodeThatReadsNothingHoldsUpNoOther) {
  std::atomic<Awaited> outlook{Awaited::kMayJoin};
  CoordinatorNodeRun run(2, 1, Cluster::kNo, [&outlook](RunRequest& request) {
    request.awaited = [&outlook] { return outlook.load(); };
  });
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Arrive());
  run.network().SetRoom(base::quantity::Bytes(
      std::uint64_t{network::transport::kFrameHeaderBytes}));
  FakeRenderNode deaf(run, 1, 0, "render-02");
  ASSERT_TRUE(deaf.Arrive());

  const bool joined = node.ReadRun().has_value() && node.Ready();
  if (!joined) {
    // Ends the stalled send, and the run with both render nodes gone, so
    // that the test fails instead of hanging.
    deaf.Vanish();
    node.Vanish();
    outlook = Awaited::kGone;
  }
  ASSERT_TRUE(joined) << "the render node that reads nothing holds the "
                         "coordinator node";
  ASSERT_EQ(node.AwaitFrame(), 0U);
  RenderTheRest(node, 2, 0);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

}  // namespace
}  // namespace umbra::coordinator::run
