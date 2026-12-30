// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a run survives the render nodes that it loses, and those that leave
// (include/umbra/coordinator/run/coordinator_node.h).
//
// A machine of a cluster may crash, hang or be switched off during a render. A
// pass that it was rendering must not go missing from the image, and must not
// count twice. So the coordinator node remembers which render node holds each
// pass (include/umbra/contract/pass/pass_ledger.h). When it loses a render
// node, the passes that render node held return, and go to another.
//
// The test plays the render nodes by hand, over a network in memory, and moves
// the clock itself (tests/coordinator/run/fake_render_node.h). The tests check
// these properties:
//
// 1. A lost render node takes with it only the passes it holds. Those are the
//    passes handed to it that no folded partial film holds.
// 2. Those passes answer the next request, before any new image tile. The
//    render node may be lost in the middle of a partial film, in the middle of
//    a zone, or between two partial films. Every pass folds exactly once, and
//    the other render nodes finish the run. A render node lost in the middle
//    of its zone returns the passes of each image tile that no partial film
//    holds.
// 3. A render node that leaves sends its partial films first. Only the passes
//    that no partial film holds return. The coordinator node warns of a leave
//    for a problem, and logs a leave that was asked for at info. It does the
//    same when the render node leaves before it is accepted.
// 4. A render node silent for 5 s is lost, whether it is joining or accepted.
//    The coordinator node waits for a render node it hears, however long it
//    goes without a partial film.
// 5. A render node at fault is lost, as if its connection closed. It is at
//    fault when its message does not decode, or when a chunk goes beyond its
//    partial film or ends in the middle of a pixel. It is also at fault when
//    its partial film holds a pass that was not handed to it. The run goes on,
//    and the other render nodes keep their passes.
// 6. Once the last render node is gone, a run with a cluster waits for another.
//    A run without a cluster fails. A listener that fails lets nobody join any
//    more, and the run goes on with the render nodes that are connected.
// 7. A render node may lose one device and stay in the run. It returns the
//    passes the device lost, and they answer the next request. A render node
//    that says it lost passes of the partial film it is sending is at fault,
//    and is lost. A render node is lost too when its lost passes, added to
//    those of its film, are more than their count holds.
// 8. A render node that stops reading is lost once a send to it makes no
//    progress for 5 s. Meanwhile, the other render nodes still get their
//    messages, and a heartbeat every second. The heartbeats start with the run,
//    before the render node is accepted.
// 9. A render node that connects and reads nothing holds up no other render
//    node. Each has an outbox of its own
//    (include/umbra/network/service/outbox.h), so only the sends to it stall.
// 10. The coordinator node warns of a render node that is still opening its
//    stage after 30 s, 1 min, 2 min and so on. The render node is not lost, and
//    may still join.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::quantity::PassCount;

using ::umbra::base::diagnostic::LogLevel;
using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::BeatFor;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::kPatience;
using ::umbra::coordinator::run::scripted::kQuiet;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tests of the losses. The suite initializes StageRender once, before its
// first test.
class LossesTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The warnings of `logged` that a render node is still opening its stage, in
// order.
std::vector<std::string> SlowStages(
    const base::diagnostic::testing::LogCapture& logged) {
  std::vector<std::string> lines;
  for (const auto& message : logged.Messages()) {
    if (message.level == LogLevel::kWarning &&
        message.message.contains("still opening the stage")) {
      lines.push_back(message.message);
    }
  }
  return lines;
}

// Has `node`, the only render node left, render the rest of frame 0's one
// image tile. The one product has `samples` passes, and `folded` of them are
// folded. The render node repeats two steps until every pass is folded:
//
// 1. It asks for a zone.
// 2. It sends a partial film of the zone.
//
// Expects the coordinator node to say then that no pass is left, and to end the
// run. Returns the passes of the zones the render node got, in order.
std::vector<Passes> RenderTheRest(FakeRenderNode& node, std::uint32_t samples,
                                  std::uint32_t folded) {
  std::vector<Passes> zones;
  while (folded < samples) {
    const Passes taken = node.Ask(0);
    if (taken.first >= taken.second) {
      ADD_FAILURE() << "an empty zone with passes left";
      break;
    }
    zones.push_back(taken);
    node.SendFilm(0, taken.first, taken.second);
    folded += taken.second - taken.first;
  }
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  return zones;
}

// Expects `figures` to hold one product frame of `samples` passes, with
// each pass folded exactly once.
void ExpectFoldedOnce(const RunFigures& figures, std::uint32_t samples) {
  ASSERT_EQ(figures.products.size(), 1U);
  EXPECT_EQ(scripted::OneZone(figures.products.front().folded),
            PassCount(samples));
  EXPECT_EQ(figures.products.front().passes_folded.Value(), samples);
}

// A render node lost in the middle of a partial film returns the passes of that
// partial film. The first of two render nodes takes the one image tile with its
// 2 passes, and is lost after it sends the header alone. The coordinator node
// discards what it received. The returned passes answer the second render
// node's request.
TEST_F(LossesTest, ARenderNodeLostMidFilmReturnsTheFilmsPasses) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode lost(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 2}));
  lost.SendFilmHead(0, 0, 2);
  lost.Vanish();
  const std::vector<Passes> zones = RenderTheRest(other, 2, 0);
  EXPECT_EQ(zones, (std::vector<Passes>{{0, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_FALSE(figures->render_nodes.at(0).gone.empty());
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node that sends a message that does not decode is lost. The first of
// two render nodes holds the passes of the image, and sends a kCommitted of one
// meaningless byte. The coordinator node closes its connection. The passes it
// held answer the second render node's request, which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAMalformedMessageIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode malformed(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(malformed.Join().has_value());
  ASSERT_EQ(malformed.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(malformed.Ask(0), (Passes{0, 2}));
  const std::array<std::byte, 1> garbage{std::byte{0xFF}};
  malformed.SendRaw(MessageKind::kCommitted, garbage);
  EXPECT_EQ(malformed.Next().kind, MessageKind::kNone);
  const std::vector<Passes> zones = RenderTheRest(other, 2, 0);
  EXPECT_EQ(zones, (std::vector<Passes>{{0, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("malformed"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// Runs two render nodes, of which the first sends the header of its partial
// film, then a chunk of `floats` floats. Checks that the coordinator node loses
// the first for a reason that contains `reason`, and discards its partial film.
// Checks too that the second completes the run, and that each pass folds once.
void ExpectLostByChunk(std::size_t floats, std::string_view reason) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode faulty(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(faulty.Join().has_value());
  ASSERT_EQ(faulty.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(faulty.Ask(0), (Passes{0, 2}));
  faulty.SendFilmHead(0, 0, 2);
  faulty.SendChunk(0, floats);
  EXPECT_EQ(faulty.Next().kind, MessageKind::kNone);
  const std::vector<Passes> zones = RenderTheRest(other, 2, 0);
  EXPECT_EQ(zones, (std::vector<Passes>{{0, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains(reason))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node that sends more floats than its partial film has is lost. The
// first of two render nodes sends the header of its partial film, then a chunk
// of 24 floats.
//
// The whole partial film has 20 floats: a count for each of its 4 pixels, then
// 4 channels for each. The chunk holds one pixel of 4 channels too many. It
// ends on a whole pixel, so its length is all that is wrong with it. The
// coordinator node loses the render node and discards the partial film. The
// passes answer the second render node's request, which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAChunkBeyondItsFilmIsLost) {
  ExpectLostByChunk(scripted::kPixels + scripted::kFloats + 4,
                    "beyond the film's floats");
}

// A render node that sends a chunk that ends in the middle of a pixel is lost.
// The first of two render nodes sends the header of its partial film, then a
// chunk of 17 floats.
//
// The partial film has 20 floats, so the chunk does not go beyond it. But a
// chunk must end on a whole pixel. This one holds the 4 counts and 13 channels,
// so it ends after the first channel of the last pixel. The coordinator node
// loses the render node, and the second render node completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAChunkThatEndsWithinAPixelIsLost) {
  ExpectLostByChunk(scripted::kPixels + scripted::kFloats - 3,
                    "ending within a pixel");
}

// A render node that sends a pass it does not hold is lost, and no other is.
// The first of two render nodes holds the 2 passes of the image. It sends a
// partial film of pass 0, which folds. Then it sends the header of a partial
// film of passes 0 and 1. If the coordinator node took it, pass 0 would fold
// twice. It refuses it, and loses the first render node. Pass 1 answers the
// second render node's request, which completes the run.
TEST_F(LossesTest, ARenderNodeThatSendsAFilmOfPassesItDoesNotHoldIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode taker(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(taker.Join().has_value());
  ASSERT_EQ(taker.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(taker.Ask(0), (Passes{0, 2}));
  taker.SendFilm(0, 0, 1);
  taker.SendFilmHead(0, 0, 2);
  EXPECT_EQ(taker.Next().kind, MessageKind::kNone);
  const std::vector<Passes> zones = RenderTheRest(other, 2, 1);
  EXPECT_EQ(zones, (std::vector<Passes>{{1, 2}}));
  // A coordinator node that wrongly accepted the partial film would now wait
  // for the first render node. Closing the connection makes the test fail then,
  // rather than hang.
  taker.Vanish();

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("does not hold"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node that says it lost passes of the partial film it is sending is
// lost. The two contradict each other: those passes fold with the partial film,
// and a lost pass would be rendered again and fold twice. The first of two
// render nodes holds the 2 passes of the image. It sends the header of a
// partial film of pass 0, then says a device lost both passes, pass 0 among
// them. The coordinator node loses it and discards the partial film. Both
// passes answer the second render node's request.
TEST_F(LossesTest, ARenderNodeThatLosesPassesOfItsArrivingFilmIsLost) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode loser(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(loser.Join().has_value());
  ASSERT_EQ(loser.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(loser.Ask(0), (Passes{0, 2}));
  loser.SendFilmHead(0, 0, 1);
  loser.Lose(0, PassCount(2), 0);
  EXPECT_EQ(loser.Next().kind, MessageKind::kNone);
  const std::vector<Passes> zones = RenderTheRest(other, 2, 0);
  EXPECT_EQ(zones, (std::vector<Passes>{{0, 2}}));
  // A coordinator node that wrongly kept the partial film would now wait for
  // its last chunk. Closing the connection makes the test fail then, rather
  // than hang.
  loser.Vanish();

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("arriving"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

// A render node lost in the middle of a zone returns only the passes no partial
// film holds. The first render node gets the one image tile with its 3 passes.
// It sends a partial film of the first pass, then is lost. Only the other 2
// passes return.
TEST_F(LossesTest, ARenderNodeLostMidZoneReturnsThePassesItSentNoFilmOf) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 3}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  const std::vector<Passes> zones = RenderTheRest(other, 3, 1);
  EXPECT_EQ(zones, (std::vector<Passes>{{1, 3}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 3);
}

// A render node of a run on CPU devices, lost in the middle of its zone,
// returns the passes of each image tile that no partial film holds. The image
// is 65 image tiles in a row: a zone of 64 and a zone of 1. Each render node
// gets a zone, with all 40 passes. The first sends a partial film in which
// image tiles 0 to 9 reached pass 40, and the others pass 16, then is lost.
// The passes 16 to 40 of image tiles 10 to 63 answer the second render node's
// next request. Every pass of every image tile folds exactly once.
TEST_F(LossesTest, ARenderNodeLostMidZoneReturnsThePassesOfEachImageTile) {
  constexpr std::uint32_t kSamples = 40;
  constexpr scripted::Resolution kRow{.width = 65 * 16, .height = 16};
  auto stage = StageRender::Open(scripted::StageOf(kSamples, 1, kRow));
  ASSERT_TRUE(stage.has_value()) << stage.error().message();
  CoordinatorNodeRun run(*std::move(stage), 1, Cluster::kNo,
                         [](RunRequest& request) {
                           request.kind = contract::metric::DeviceKind::kCpu;
                         });
  FakeRenderNode lost(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  for (FakeRenderNode* const node : {&lost, &other}) {
    node->SetResolution(kRow);
    ASSERT_TRUE(node->Join().has_value());
    ASSERT_EQ(node->AwaitFrame(), 0U);
  }
  const auto zone = [](std::uint32_t first, std::uint32_t end) {
    return contract::product::Zone{
        .first = base::quantity::ImageTileIndex(first),
        .end = base::quantity::ImageTileIndex(end),
    };
  };

  const network::protocol::HandedZone first = lost.AskProduct(0);
  EXPECT_EQ(first.zone, zone(0, 64));
  EXPECT_EQ(first.passes.first.Value(), 0U);
  EXPECT_EQ(first.passes.end.Value(), kSamples);
  const network::protocol::HandedZone second = other.AskProduct(0);
  EXPECT_EQ(second.zone, zone(64, 65));
  EXPECT_EQ(second.passes.end.Value(), kSamples);
  contract::film::ZonePasses sent(zone(0, 10), PassCount(kSamples));
  sent.Add(zone(10, 64), PassCount(16));
  lost.SendZonesFilm(0, sent, 16.0F);
  lost.Vanish();
  other.SendFilm(0, 0, kSamples);
  const network::protocol::HandedZone returned = other.AskProduct(0);
  EXPECT_EQ(returned.zone, zone(10, 64));
  EXPECT_EQ(returned.passes.first.Value(), 16U);
  EXPECT_EQ(returned.passes.end.Value(), kSamples);
  other.SendFilm(0, 16, kSamples);
  EXPECT_TRUE(other.NextZone().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded,
            contract::film::ZonePasses(zone(0, 65), PassCount(kSamples)));
  EXPECT_EQ(figures->products.front().passes_folded.Value(), kSamples);
}

// A lost render node's entry in the frame's report holds only what the
// coordinator node measured. The render node is lost mid-frame, so it sends no
// figures of the frame. Its entry, and the JSON that stats.<frame>.json gets,
// say that it is lost, and why. They also hold:
//
// - the passes folded from its partial films;
// - the bytes received from it;
// - the passes that returned.
//
// The other render node's entry also holds the figures that it sends as the run
// ends.
TEST_F(LossesTest, ALostRenderNodesEntryHoldsTheCoordinatorNodesMeasuresOnly) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode lost(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(lost.Ask(0), (Passes{0, 3}));
  lost.SendFilm(0, 0, 1);
  lost.Vanish();
  RenderTheRest(other, 3, 1);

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
  EXPECT_EQ(gone.measures.passes_returned.Value(), 2U);
  EXPECT_GT(gone.measures.received_bytes, base::quantity::Bytes());
  const auto line = base::bridge::json::Serialize(RenderNodeOf(gone));
  ASSERT_TRUE(line.has_value());
  EXPECT_NE(line->find(R"("lost":true)"), std::string::npos) << *line;
  EXPECT_NE(line->find(R"("passes":1,)"), std::string::npos) << *line;
  EXPECT_NE(line->find(R"("passes_returned":2)"), std::string::npos) << *line;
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

// A render node lost between two partial films returns nothing. The image is
// 65 image tiles. The first render node gets a zone of 64 of them, sends a
// partial film of the whole zone, then is lost. It holds no pass by then. The
// second render node renders the image tile that was not handed out yet.
TEST_F(LossesTest, ARenderNodeLostBetweenFilmsReturnsNothing) {
  const auto run = scripted::RowRun(2, 65);
  ASSERT_NE(run, nullptr);
  const auto lost = scripted::RowNode(*run, 65, "render-01");
  const auto other = scripted::RowNode(*run, 65, "render-02");

  EXPECT_EQ(lost->Ask(0), (Passes{0, 2}));
  lost->SendFilm(0, 0, 2);
  lost->Vanish();
  EXPECT_EQ(scripted::TilesOf(other->AskProduct(0)),
            (scripted::ImageTiles{64, 65}));
  other->SendFilm(0, 0, 2);
  EXPECT_EQ(RenderTheRest(*other, 2, 2), std::vector<Passes>{});

  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// The passes that a lost render node returns answer a request that already
// waits. The first render node holds every pass of the frame. The second asks,
// and gets no answer. Then the first is lost, and the second gets its 2 passes.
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
  const contract::film::PassBatch returned = other.NextZone();
  EXPECT_EQ((Passes{returned.first.Value(), returned.end.Value()}),
            (Passes{0, 2}));
  other.SendFilm(0, 0, 2);
  EXPECT_TRUE(other.NextZone().IsEmpty());
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A render node that leaves returns only the passes no partial film holds. The
// render node holds the image's 3 passes. It sends a partial film of the
// first, then leaves, as it was asked to. The other 2 passes return, and the
// other render node renders them. The log says at info that the render node
// left, and does not warn of it.
TEST_F(LossesTest, ALeaveReturnsOnlyWhatNoFilmHolds) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode leaving(run, 2, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(leaving.Join().has_value());
  ASSERT_EQ(leaving.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(leaving.Ask(0), (Passes{0, 3}));
  leaving.SendFilm(0, 0, 1);
  leaving.Leave("it was asked to stop");
  EXPECT_EQ(leaving.Next().kind, MessageKind::kNone);
  const std::vector<Passes> zones = RenderTheRest(other, 3, 1);
  EXPECT_EQ(zones, (std::vector<Passes>{{1, 3}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 3);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(0).gone, "left: it was asked to stop");
  EXPECT_TRUE(logged.TextAt(LogLevel::kInfo)
                  .contains("(render-01) left the run: it was asked to stop\n"))
      << logged.Text();
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("left the run"))
      << logged.Text();
}

// A render node whose device fails returns the passes the device lost, and
// renders on. The render node holds the image's 4 passes. It sends a partial
// film of pass 0. Then it says that a device lost all 4. Pass 0 is folded, and
// no longer the render node's, so only passes 1 to 3 return. They make the
// render node's next zone.
TEST_F(LossesTest, ARenderNodeReturnsThePassesItsFailedDeviceLost) {
  CoordinatorNodeRun run(4, 1);
  FakeRenderNode node(run, 2, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  EXPECT_EQ(node.Ask(0), (Passes{0, 4}));
  node.SendFilm(0, 0, 1);
  node.Lose(0, PassCount(4), 1);
  const std::vector<Passes> zones = RenderTheRest(node, 4, 1);
  EXPECT_EQ(zones, (std::vector<Passes>{{1, 4}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 4);
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const RenderNodeFrame& stayed = figures->frames.front().render_nodes.front();
  EXPECT_EQ(stayed.lost, RenderNodeFrame::Lost::kNo);
  EXPECT_TRUE(stayed.gone.empty());
  EXPECT_EQ(stayed.measures.passes_returned.Value(), 3U);
}

// A render node that leaves because its device failed does not fail the run.
// The run keeps the error it gave and warns of it, and the other render node
// renders the passes that return.
TEST_F(LossesTest, ARenderNodeLeavingForAFailedDeviceIsNoFailure) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode failing(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(failing.Join().has_value());
  ASSERT_EQ(failing.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(failing.Ask(0), (Passes{0, 2}));
  failing.LeaveForAProblem("it failed to render frame 0", "cpu0: out of luck");
  EXPECT_EQ(RenderTheRest(other, 2, 0), (std::vector<Passes>{{0, 2}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  EXPECT_EQ(figures->render_nodes.at(0).gone,
            "left: it failed to render frame 0: cpu0: out of luck");
  EXPECT_TRUE(logged.TextAt(LogLevel::kWarning)
                  .contains("(render-01) left the run: it failed to render "
                            "frame 0: cpu0: out of luck\n"))
      << logged.Text();
}

// The coordinator node warns of a render node that leaves because its products
// differ. That leave gives a reason and no error, and is a problem all the
// same. The run goes on with the other render node.
TEST_F(LossesTest, ARenderNodeLeavingForOtherProductsIsWarnedOf) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode differing(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(differing.Join().has_value());
  ASSERT_EQ(differing.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  differing.LeaveForAProblem("frame 0's products differ");
  EXPECT_EQ(differing.Next().kind, MessageKind::kNone);
  EXPECT_EQ(RenderTheRest(other, 1, 0), (std::vector<Passes>{{0, 1}}));

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 1);
  EXPECT_EQ(figures->render_nodes.at(0).gone,
            "left: frame 0's products differ");
  EXPECT_TRUE(
      logged.TextAt(LogLevel::kWarning)
          .contains("(render-01) left the run: frame 0's products differ\n"))
      << logged.Text();
}

// The coordinator node warns of a leave for a problem that arrives once every
// pass is folded, too. It then waits only for the last figures of the render
// nodes. One render node renders the whole frame, and is told that the run
// ends. The other fails before it hears that.
TEST_F(LossesTest, ALeaveForAProblemAfterTheLastPassIsWarnedOf) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode failing(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(failing.Join().has_value());
  ASSERT_EQ(failing.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(RenderTheRest(other, 1, 0), (std::vector<Passes>{{0, 1}}));
  failing.LeaveForAProblem("it failed to render frame 0", "cpu0: out of luck");

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 1);
  EXPECT_TRUE(logged.TextAt(LogLevel::kWarning)
                  .contains("(render-01) left the run: it failed to render "
                            "frame 0: cpu0: out of luck\n"))
      << logged.Text();
}

// The coordinator node waits for a render node it hears, however long its first
// zone takes. The image is 128 image tiles, so each render node gets a zone of
// 64. The slow one's zone takes a minute, or 60 times T. The render node sends
// a heartbeat every second meanwhile, so it is never silent. Once its partial
// film folds, the run ends.
TEST_F(LossesTest, ARenderNodeHeardIsWaitedForHoweverLongItsFirstPass) {
  const auto owned = scripted::RowRun(2, 128);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto slow_node = scripted::RowNode(run, 128, "render-01");
  const auto other_node = scripted::RowNode(run, 128, "render-02");
  FakeRenderNode& slow = *slow_node;
  FakeRenderNode& other = *other_node;

  EXPECT_EQ(slow.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(other.Ask(0), (Passes{0, 2}));
  other.SendFilm(0, 0, 2);
  for (int second = 0; second < 60; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    slow.Beat(0);
    other.Beat(0);
  }
  EXPECT_TRUE(slow.StaysQuiet());
  slow.SendFilm(0, 0, 2);
  EXPECT_TRUE(slow.NextZone().IsEmpty());
  EXPECT_TRUE(other.NextZone().IsEmpty());
  EXPECT_EQ(slow.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(other.Next().kind, MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.empty());
}

// A joining render node silent for 5 s is lost, as an accepted one is. It
// connects, sends one heartbeat as it opens its stage, and then hangs.
//
// The run's end shows the loss. The only accepted render node has one device,
// which does not fit the frame. The run could fail at once, but the joining
// render node may have a device that fits. So the run waits for it. Once it is
// lost, no device is left that could fit, and the run fails.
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

// A run without a cluster fails once the render node that it counts on hangs as
// it joins, and is lost. The render node's process still runs, so the run's
// caller goes on saying that it may join. But its connection is closed, and it
// cannot join any more.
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
  EXPECT_TRUE(figures.error().message().contains("the one it started was lost"))
      << figures.error().message();
}

// A run without a cluster fails once it loses its last render node. The error
// names the render node, and says why it was lost. Here the render node holds
// the image's passes, and sends nothing for more than 5 s.
TEST_F(LossesTest, TheLastRenderNodeLostWithoutAClusterFailsTheRun) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode silent(run, 1, 0, "render-01");
  ASSERT_TRUE(silent.Join().has_value());
  ASSERT_EQ(silent.AwaitFrame(), 0U);
  EXPECT_EQ(silent.Ask(0), (Passes{0, 2}));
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

// A run with a cluster waits for another render node once it loses its last
// one. The next render node to join gets the passes that returned.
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
  EXPECT_EQ(next.Ask(0), (Passes{0, 2}));
  next.SendFilm(0, 0, 2);
  RenderTheRest(next, 2, 2);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
}

// A listener that fails ends no frame while a render node is connected. The
// render node folds pass 0 of 2, and the listener fails. The coordinator node
// warns once that no render node joins the run any more. The run goes on: the
// render node folds pass 1, and the run completes.
TEST_F(LossesTest, AFailedListenerLeavesTheRunToTheRenderNodesConnected) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(2, 1, Cluster::kYes);
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 2}));
  node.SendFilm(0, 0, 1);

  run.FailListener();
  EXPECT_TRUE(logged.HasLoggedWithin("accept: invalid argument", kPatience));
  EXPECT_FALSE(run.EndsWithin(kQuiet)) << "the failed listener ended the run";

  node.SendFilm(0, 1, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  const auto messages = logged.Messages();
  EXPECT_EQ(std::ranges::count_if(messages,
                                  [](const auto& message) {
                                    return message.level ==
                                               LogLevel::kWarning &&
                                           message.message.contains("listener");
                                  }),
            1)
      << logged.TextAt(LogLevel::kWarning);
}

// The coordinator node sends a render node a heartbeat once a second of its
// clock has passed. The render node hears from it so even when it has nothing
// to say.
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

// The heartbeats start with the run. A render node that opens its stage hears
// one once a second of the clock has passed, though it is not accepted yet.
TEST_F(LossesTest, TheCoordinatorNodeSendsHeartbeatsToAJoiningRenderNode) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode joining(run, 1, 0, "render-01");
  ASSERT_TRUE(joining.Connect().has_value());
  // The heartbeat thread may start, or see the render node, only after a step
  // of the clock. So the test steps it until a heartbeat comes.
  MessageKind heard = MessageKind::kNone;
  for (int second = 0; second < 60 && heard == MessageKind::kNone; ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    joining.Beat(0);
    heard = joining.NextAny(kQuiet).kind;
  }
  EXPECT_EQ(heard, MessageKind::kHeartbeat);

  // The render node may still join, and renders the run.
  ASSERT_TRUE(joining.Ready());
  ASSERT_EQ(joining.AwaitFrame(), 0U);
  RenderTheRest(joining, 2, 0);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
}

// The coordinator node warns of a render node that is slow to open its stage,
// and loses nobody. The time that the render node has been joining doubles from
// one line to the next: 30 s, 1 min, 2 min. Two render nodes join at once here,
// the second 10 s after the first, and nobody renders. Each has lines of its
// own, counted from its own run.
//
// Each line gives the time when it is logged, so one that comes too early shows
// in its text. At each time when a line is due, the test waits for it before it
// moves the clock on.
TEST_F(LossesTest, EachRenderNodeSlowToOpenItsStageIsWarnedOfEverMoreRarely) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode first(run, 1, 0, "render-01");
  FakeRenderNode second(run, 1, 0, "render-02");
  ASSERT_TRUE(first.Connect().has_value());
  BeatFor(run, std::chrono::seconds(10), {&first});
  ASSERT_TRUE(second.Connect().has_value());

  // How long the clock moves until each line, and the line.
  const std::vector<std::pair<std::chrono::seconds, std::string>> due = {
      {std::chrono::seconds(20),
       "render node 1 (render-01) is still opening the stage after 30.00 s"},
      {std::chrono::seconds(10),
       "render node 2 (render-02) is still opening the stage after 30.00 s"},
      {std::chrono::seconds(20),
       "render node 1 (render-01) is still opening the stage after 1 min 0 s"},
      {std::chrono::seconds(10),
       "render node 2 (render-02) is still opening the stage after 1 min 0 s"},
      {std::chrono::seconds(50),
       "render node 1 (render-01) is still opening the stage after 2 min 0 s"},
      {std::chrono::seconds(10),
       "render node 2 (render-02) is still opening the stage after 2 min 0 s"},
  };
  std::vector<std::string> expected;
  for (const auto& [wait, line] : due) {
    BeatFor(run, wait, {&first, &second});
    EXPECT_TRUE(logged.HasLoggedWithin(line, kPatience)) << line;
    expected.push_back(line);
  }

  second.Vanish();
  ASSERT_TRUE(first.Ready());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  RenderTheRest(first, 1, 0);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(SlowStages(logged), expected);
}

// A render node that joins after its first line gives no other, and renders.
// The first render node is in the run meanwhile. The image is 128 image tiles.
// The first render node holds a zone of 64, and lets the slow one render the
// others.
TEST_F(LossesTest, ARenderNodeThatJoinsAfterItsFirstLineGivesNoOther) {
  const base::diagnostic::testing::LogCapture logged;
  const auto owned = scripted::RowRun(2, 128);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto rendering_node = scripted::RowNode(run, 128, "render-01");
  FakeRenderNode& rendering = *rendering_node;
  FakeRenderNode slow(run, 1, 0, "render-02");
  slow.SetResolution({.width = 128 * 16, .height = 16});
  EXPECT_EQ(rendering.Ask(0), (Passes{0, 2}));
  ASSERT_TRUE(slow.Connect().has_value());

  const std::string line =
      "render node 2 (render-02) is still opening the stage after 30.00 s";
  BeatFor(run, std::chrono::seconds(30), {&rendering, &slow});
  EXPECT_TRUE(logged.HasLoggedWithin(line, kPatience));
  ASSERT_TRUE(slow.Ready());
  ASSERT_EQ(slow.AwaitFrame(), 0U);
  BeatFor(run, std::chrono::seconds(40), {&rendering, &slow});

  EXPECT_EQ(slow.Ask(0), (Passes{0, 2}));
  slow.SendFilm(0, 0, 2);
  rendering.SendFilm(0, 0, 2);
  EXPECT_TRUE(slow.NextZone().IsEmpty());
  EXPECT_TRUE(rendering.NextZone().IsEmpty());
  EXPECT_EQ(slow.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(rendering.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  EXPECT_EQ(SlowStages(logged), std::vector<std::string>{line});
}

// The coordinator node never warns of a render node that opens its stage in
// less than 30 s, however long the run goes on.
TEST_F(LossesTest, AStageThatOpensWithin30SecondsGivesNoLine) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Connect().has_value());
  BeatFor(run, std::chrono::seconds(29), {&node});
  ASSERT_TRUE(node.Ready());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  BeatFor(run, std::chrono::seconds(40), {&node});
  RenderTheRest(node, 1, 0);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_TRUE(SlowStages(logged).empty()) << logged.Text();
}

// A render node that was asked to stop may leave before it is accepted. The
// coordinator node logs that at info. It warns only of a render node that
// leaves before it is accepted for a problem, and names the error. Only that
// one counts as turned away. The run goes on with a third render node.
TEST_F(LossesTest, OnlyALeaveForAProblemBeforeTheAcceptanceIsWarnedOf) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1);
  FakeRenderNode asked(run, 1, 0, "render-01");
  FakeRenderNode failing(run, 1, 0, "render-02");
  ASSERT_TRUE(asked.Connect().has_value());
  ASSERT_TRUE(failing.Connect().has_value());

  asked.Leave("it was asked to stop");
  EXPECT_EQ(asked.Next().kind, MessageKind::kNone);
  failing.LeaveForAProblem("cannot open the scene", "no such file");
  EXPECT_EQ(failing.Next().kind, MessageKind::kNone);

  FakeRenderNode other(run, 1, 0, "render-03");
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);
  RenderTheRest(other, 1, 0);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(figures->turned_away.front().host,
            base::identity::HostName("render-02"));
  EXPECT_EQ(figures->turned_away.front().reason,
            "cannot open the scene: no such file");
  EXPECT_TRUE(logged.TextAt(LogLevel::kInfo)
                  .contains("(render-01) left before it joined: it was asked "
                            "to stop\n"))
      << logged.Text();
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("render-01"))
      << logged.Text();
  EXPECT_TRUE(logged.TextAt(LogLevel::kWarning)
                  .contains("(render-02) cannot take part in the run: cannot "
                            "open the scene: no such file\n"))
      << logged.Text();
}

// A render node of the other kind of device than the run's leaves before it
// joins. That is no problem: the coordinator node logs it at info, and counts
// the render node neither as turned away nor as lost. The run goes on with a
// render node of its kind.
TEST_F(LossesTest, ARenderNodeOfTheOtherKindIsNeitherTurnedAwayNorLost) {
  const base::diagnostic::testing::LogCapture logged;
  CoordinatorNodeRun run(1, 1, Cluster::kYes);
  FakeRenderNode other(run, 1, 0, "render-01");
  ASSERT_TRUE(other.Connect().has_value());

  other.LeaveForTheOtherKind("the run renders on CPU devices");
  EXPECT_EQ(other.Next().kind, MessageKind::kNone);

  FakeRenderNode node(run, 1, 0, "render-02");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  RenderTheRest(node, 1, 0);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_TRUE(figures->turned_away.empty());
  EXPECT_TRUE(logged.TextAt(LogLevel::kInfo)
                  .contains("(render-01) takes no part in the run: the run "
                            "renders on CPU devices\n"))
      << logged.Text();
  EXPECT_FALSE(logged.TextAt(LogLevel::kWarning).contains("render-01"))
      << logged.Text();
}

// The coordinator node tells the kind of the run to each render node that
// connects. The case is a run on GPUs.
TEST_F(LossesTest, ARenderNodeIsToldTheKindOfTheRun) {
  CoordinatorNodeRun run(1, 1, Cluster::kNo, [](RunRequest& request) {
    request.kind = contract::metric::DeviceKind::kGpu;
  });
  FakeRenderNode node(run, 1);
  const auto sent = node.Join();
  ASSERT_TRUE(sent.has_value());
  EXPECT_EQ(sent->kind, contract::metric::DeviceKind::kGpu);
  ASSERT_EQ(node.AwaitFrame(), 0U);
  RenderTheRest(node, 1, 0);
  EXPECT_TRUE(run.Result().has_value());
}

// A send that stalls to one render node delays no message to another. The
// second of two render nodes holds a pass. Then it stops reading, though its
// own heartbeats still come. Its connection has room for two unread heartbeats,
// and the next send to it stalls.
//
// The image is 128 image tiles, and each render node holds a zone of 64. The
// first render node asks for more. Every image tile is handed out, so its
// request waits. At each second of the clock, it still receives its heartbeat.
// Once a send to the second one has made no progress for 5 s, the coordinator
// node loses it. The zone that it held then answers the first one's request.
TEST_F(LossesTest, AStalledSendLosesOnlyItsRenderNode) {
  const auto owned = scripted::RowRun(2, 128);
  ASSERT_NE(owned, nullptr);
  CoordinatorNodeRun& run = *owned;
  const auto other_node = scripted::RowNode(run, 128, "render-01");
  FakeRenderNode& other = *other_node;
  FakeRenderNode stalled(run, 1, 0, "render-02");
  stalled.SetResolution({.width = 128 * 16, .height = 16});
  run.network().SetRoom(base::quantity::Bytes(
      std::uint64_t{2 * network::transport::kFrameHeaderBytes}));
  ASSERT_TRUE(stalled.Join().has_value());
  ASSERT_EQ(stalled.AwaitFrame(), 0U);
  EXPECT_EQ(other.Ask(0), (Passes{0, 2}));
  EXPECT_EQ(stalled.Ask(0), (Passes{0, 2}));
  other.SendFilm(0, 0, 2);
  other.AskOnly(0);

  // The stalled render node reads nothing from here on.
  std::optional<scripted::Message> answer;
  for (int second = 0; second < 30 && !answer.has_value(); ++second) {
    run.clock().Advance(std::chrono::milliseconds(1000));
    other.Beat(0);
    // Its heartbeat fails once the coordinator node has lost it.
    static_cast<void>(stalled.TryBeat(0));
    scripted::Message next = other.NextAny();
    if (next.kind == MessageKind::kZone) {
      answer = std::move(next);
      next = other.NextAny();
    }
    ASSERT_EQ(next.kind, MessageKind::kHeartbeat) << "at second " << second;
  }
  ASSERT_TRUE(answer.has_value());
  const auto taken = network::protocol::ReadHandedZone(answer->payload);
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(scripted::TilesOf(*taken), (scripted::ImageTiles{64, 128}));
  EXPECT_EQ(scripted::PassesOf(*taken), (Passes{0, 2}));
  other.SendZonesFilm(0, scripted::TilePasses(64, 128, 0, 2), 2.0F);
  EXPECT_TRUE(other.NextZone().IsEmpty());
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

// A joining render node that reads nothing holds up no other render node. The
// first render node connects with room forevery message. The second connects
// with room for less than the run's message, and reads nothing. So the
// coordinator node's send of the run to it stalls.
//
// The first one reads its run, is accepted, and renders the frame, while that
// send still stalls. The run's caller says that a render node may still join,
// so the run does not fail while none has.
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

// A render node that says it lost more passes than a count holds, together
// with those of the partial film it is sending, is lost. A count of passes has
// 32 bits, so it holds at most 4294967295. The first of two render nodes holds
// the 2 passes of the image. It sends the header of a partial film of pass 0,
// then says that a device lost 4294967295 passes. With the film's pass that is
// 4294967296, which a count that wraps would hold as 0: fewer than the render
// node holds. The coordinator node would then take both passes back and still
// fold the film, so pass 0 would count twice. The coordinator node loses the
// render node instead and discards the partial film. Both passes answer the
// second render node's request, and each folds once.
TEST_F(LossesTest, ALossThatWrapsWithTheArrivingFilmLosesItsRenderNode) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode loser(run, 1, 0, "render-01");
  FakeRenderNode other(run, 1, 0, "render-02");
  ASSERT_TRUE(loser.Join().has_value());
  ASSERT_EQ(loser.AwaitFrame(), 0U);
  ASSERT_TRUE(other.Join().has_value());
  ASSERT_EQ(other.AwaitFrame(), 0U);

  EXPECT_EQ(loser.Ask(0), (Passes{0, 2}));
  loser.SendFilmHead(0, 0, 1);
  loser.Lose(0, PassCount(std::numeric_limits<std::uint32_t>::max()), 0);
  // The coordinator node closes the connection of a render node that it
  // loses, so the render node reads its end, and its next send fails.
  EXPECT_EQ(loser.Next().kind, MessageKind::kNone);
  EXPECT_FALSE(loser.TryBeat(0));
  const std::vector<Passes> zones = RenderTheRest(other, 2, 0);
  EXPECT_EQ(zones, (std::vector<Passes>{{0, 2}}));
  // A coordinator node that wrongly kept the partial film would now wait for
  // its last chunk. Closing the connection makes the test fail then, rather
  // than hang.
  loser.Vanish();

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectFoldedOnce(*figures, 2);
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->render_nodes.at(0).gone.contains("arriving"))
      << figures->render_nodes.at(0).gone;
  EXPECT_TRUE(figures->render_nodes.at(1).gone.empty());
}

}  // namespace
}  // namespace umbra::coordinator::run
