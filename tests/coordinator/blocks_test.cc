// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a coordinator (include/umbra/coordinator/coordinator.h)
// sizes the blocks of passes it hands out, against a render node the test
// plays by hand over an InMemoryNetwork, with a clock the test steps
// (tests/coordinator/fake_render_node.h).
//
// A block holds the passes the render node renders in T at the rate the
// coordinator measured from its partial films: the passes of each film
// over the time since the last, or since the first block. So the test
// sends films of known passes at known times of the clock, and expects
// each block to be rate × T passes, at least 1, at most those left; a
// render node with no rate yet gets one pass per device; and a product
// frame starts from the rate of the same product at the frame before.
//
// Several render nodes: whichever asks while the frame has passes gets a
// block, of the oldest product that has passes to hand out, none kept for
// another; a product whose passes are all handed out but not yet folded
// holds up no request, which takes the next product's. Once the frame's
// passes run out, a request waits; once a product's every pass is folded,
// every render node is told that none is left of it, and a request waits
// for the next frame once the frame has none. A render node that
// joins mid-run is sent the frame in progress, and takes part from it.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::coordinator::scripted::CoordinatorRun;
using ::umbra::coordinator::scripted::FakeRenderNode;
using ::umbra::coordinator::scripted::Passes;
using ::umbra::coordinator::scripted::StageOf;
using ::umbra::delegate::StageRender;

class BlocksTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A render node of 2 devices, given T = 2 s in its run, gets a first block
// of 2 passes, one per device; then 2 passes a second, measured from its
// first film, make blocks of 4; then 4 passes in half a second make 8 a
// second, and a block of 16, cut to the 14 passes left.
TEST_F(BlocksTest, SizesABlockToRenderInTAtTheMeasuredRate) {
  CoordinatorRun run(20, 1, std::chrono::milliseconds(2000));
  FakeRenderNode node(run.network(), 2);
  const auto joined = node.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->film_interval, std::chrono::seconds(2));
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 6}));
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(frame, 2, 6);
  EXPECT_EQ(node.Ask(frame), (Passes{6, 20}));
  node.SendFilm(frame, 6, 20);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().films, 3U);
}

// With no rate yet, the first block is one pass per device that fit the
// frame: a render node of 3 devices, one of which sits the frame out, gets
// 2 passes.
// T is the loopback's for a render node on the coordinator's machine, and
// the network's for one beyond it: its films come less often, and its
// blocks are sized to keep it busy that long.
TEST_F(BlocksTest, ARenderNodeBeyondTheLoopbackIsGivenTheNetworksT) {
  CoordinatorRun run(20, 1, std::chrono::milliseconds(2000), Cluster::kNo,
                     [](RunRequest& request) {
                       request.network_film_interval = std::chrono::seconds(4);
                     });
  run.network().SetPeerAddress({10, 0, 0, 5});
  FakeRenderNode node(run.network(), 2);
  const auto joined = node.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->film_interval, std::chrono::seconds(4));
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 10}));
  node.SendFilm(frame, 2, 10);
  for (std::uint32_t first = 10; first < 20;) {
    const Passes block = node.Ask(frame);
    ASSERT_EQ(block.first, first);
    node.SendFilm(frame, block.first, block.second);
    first = block.second;
  }
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
}

TEST_F(BlocksTest, AFirstBlockIsOnePassPerDeviceThatFitTheFrame) {
  CoordinatorRun run(4, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 3, 1);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 4}));
  node.SendFilm(frame, 2, 4);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
}

// A rate never falls below a pass per block: a render node of 1 device
// that took 2.5 s over its first pass, with T = 1 s, gets blocks of 1.
TEST_F(BlocksTest, HandsOutOnePassAtLeast) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(2500));
  node.SendFilm(frame, 0, 1);
  EXPECT_EQ(node.Ask(frame), (Passes{1, 2}));
  node.SendFilm(frame, 1, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 3}));
  node.SendFilm(frame, 2, 3);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// A render node of 1 device renders 2 passes a second at frame 0, with
// T = 1 s; at frame 1 its first block is 2 passes, the rate of the same
// product at the frame before, not 1 for its device.
TEST_F(BlocksTest, StartsAProductFrameFromTheRateOfTheFrameBefore) {
  CoordinatorRun run(4, 2, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());

  const std::uint32_t first = node.AwaitFrame();
  EXPECT_EQ(node.Ask(first), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(first, 0, 1);
  EXPECT_EQ(node.Ask(first), (Passes{1, 3}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(first, 1, 3);
  EXPECT_EQ(node.Ask(first), (Passes{3, 4}));
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(first, 3, 4);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  const std::uint32_t second = node.AwaitFrame();
  EXPECT_EQ(second, 1U);
  EXPECT_EQ(node.Ask(second), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(second, 0, 2);
  EXPECT_EQ(node.Ask(second), (Passes{2, 4}));
  node.SendFilm(second, 2, 4);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// Two render nodes of 1 device each ask in turn, each getting the next
// block, whichever asks; their films make the frame whole, and once they
// have folded, both are told the product has no pass left.
TEST_F(BlocksTest, AnyRenderNodeThatAsksGetsABlockWhileTheFrameHasPasses) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  ASSERT_TRUE(second.Join().has_value());
  ASSERT_EQ(second.AwaitFrame(), 0U);

  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(second.Ask(0), (Passes{1, 2}));
  EXPECT_EQ(second.Ask(0), (Passes{2, 3}));
  first.SendFilm(0, 0, 1);
  second.SendFilm(0, 1, 3);
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  EXPECT_TRUE(first.NextBlock().IsEmpty());

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(0).host, "render-01");
  EXPECT_EQ(figures->render_nodes.at(1).host, "render-02");
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().passes_folded, 3U);
  EXPECT_EQ(figures->products.front().films, 2U);
}

// A render node that asks once every pass of the frame is handed gets no
// answer: its request waits, since a pass handed out may yet come back,
// until the frame's films are folded, when it is told that none is left,
// and the next frame is announced, whose passes it then gets.
TEST_F(BlocksTest, ARequestAtTheFramesEndWaitsForTheNextFrame) {
  CoordinatorRun run(2, 2, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 2}));

  node.AskOnly(0);
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 0, 2);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  EXPECT_EQ(node.AwaitFrame(), 1U);
  EXPECT_EQ(node.Ask(1), (Passes{0, 2}));
  node.SendFilm(1, 0, 2);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// A render node that joins while the second of two frames renders is sent
// that frame in its run, is announced it once accepted, and takes passes
// of it beside the render node that rendered the first.
TEST_F(BlocksTest, ARenderNodeJoiningMidRunTakesPartFromTheCurrentFrame) {
  CoordinatorRun run(4, 2, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(250));
  first.SendFilm(0, 0, 1);
  EXPECT_EQ(first.Ask(0), (Passes{1, 4}));
  first.SendFilm(0, 1, 4);
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  ASSERT_EQ(first.AwaitFrame(), 1U);
  EXPECT_EQ(first.Ask(1), (Passes{0, 4}));

  // The first render node holds every pass of frame 1 but has sent none:
  // the second joins mid-frame, and its request waits.
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame, 1U);
  EXPECT_EQ(second.AwaitFrame(), 1U);
  second.AskOnly(1);
  EXPECT_TRUE(second.StaysQuiet());
  first.SendFilm(1, 0, 4);
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  EXPECT_TRUE(second.NextBlock().IsEmpty());

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.size(), 1U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.front().frame, 1U);
}

// A render node that joins mid-frame, while passes are left, gets a block
// of the frame in progress at its first request.
TEST_F(BlocksTest, ARenderNodeJoiningMidFrameTakesItsPassesLeft) {
  CoordinatorRun run(4, 1, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));

  FakeRenderNode second(run.network(), 2, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame, 0U);
  ASSERT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(second.Ask(0), (Passes{1, 3}));
  EXPECT_EQ(first.Ask(0), (Passes{3, 4}));
  first.SendFilm(0, 0, 1);
  second.SendFilm(0, 1, 3);
  first.SendFilm(0, 3, 4);
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  EXPECT_TRUE(second.NextBlock().IsEmpty());

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded,
            device::PassRanges({{.first = 0, .end = 4}}));
}

// The run of a frame of two products of `samples` samples per pixel each.
std::unique_ptr<CoordinatorRun> TwoProductRun(std::uint32_t samples) {
  auto stage = StageRender::Open(StageOf(samples, 2));
  if (!stage.has_value()) {
    ADD_FAILURE() << stage.error().message();
    return nullptr;
  }
  return std::make_unique<CoordinatorRun>(*std::move(stage), 1,
                                          std::chrono::milliseconds(1000));
}

// The product frame and passes of `block`, as a test compares them.
std::pair<std::uint32_t, Passes> Of(const remote::PassBlock& block) {
  return {block.product.product, {block.passes.first, block.passes.end}};
}

// A product whose passes are all handed out, and not yet folded, holds up
// no request: the next takes the next product's passes at once, so that
// the render node's devices move on while the films of the first come.
// Each product is told it has no pass left once its own films are folded.
TEST_F(BlocksTest, AProductWithNoPassLeftToHandOutHoldsUpNoRequest) {
  const auto run = TwoProductRun(2);
  ASSERT_NE(run, nullptr);
  FakeRenderNode node(run->network(), 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{0, 2}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{0, 2}}));
  node.SendProductFilm(0, 0, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));
  node.SendProductFilm(0, 1, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// Passes of an earlier product returned by a render node lost go to the
// next request first, though the render node that asks has moved on to a
// later product: its devices go back to the product they left.
TEST_F(BlocksTest, PassesReturnedOfAProductLeftAreHandedOutFirst) {
  const auto run = TwoProductRun(2);
  ASSERT_NE(run, nullptr);
  FakeRenderNode node(run->network(), 1, 0, "render-01");
  FakeRenderNode lost(run->network(), 1, 0, "render-02");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);

  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{0, 1}}));
  EXPECT_EQ(Of(lost.AskProduct(0)), (std::pair{0U, Passes{1, 2}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{0, 1}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{1, 2}}));
  // Every pass handed out: the request waits, until the loss returns one.
  lost.Vanish();
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{1, 2}}));
  node.SendProductFilm(0, 0, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));
  node.SendProductFilm(0, 1, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// A render node that joins once a product is folded, and so missed its
// end, is told of it (an empty block) before its first block.
TEST_F(BlocksTest, ARenderNodeJoiningAfterAProductEndedIsToldOfIt) {
  const auto run = TwoProductRun(1);
  ASSERT_NE(run, nullptr);
  FakeRenderNode first(run->network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(Of(first.AskProduct(0)), (std::pair{0U, Passes{0, 1}}));
  first.SendProductFilm(0, 0, 0, 1);
  EXPECT_EQ(Of(first.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));

  FakeRenderNode late(run->network(), 1, 0, "render-02");
  ASSERT_TRUE(late.Join().has_value());
  ASSERT_EQ(late.AwaitFrame(), 0U);
  EXPECT_EQ(Of(late.AskProduct(0)), (std::pair{0U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductBlock()), (std::pair{1U, Passes{0, 1}}));
  late.SendProductFilm(0, 1, 0, 1);
  EXPECT_EQ(Of(first.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(late.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

}  // namespace
}  // namespace umbra::coordinator
