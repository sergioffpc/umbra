// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) sizes and hands out its
// blocks of passes. The test plays render nodes by hand over an
// InMemoryNetwork, with a clock that the test steps
// (tests/coordinator/run/fake_render_node.h).
//
// A block holds the passes that the render node renders in its film
// interval T. The coordinator node measures the render node's rate from its
// partial films. The rate is a partial film's passes over the time since
// the last partial film, or since the first block. So the test sends
// partial films of known passes at known times of the clock. It expects
// each block to hold these passes:
//
//   passes = rate × T, at least 1, at most the passes left
//
// For example, 8 passes per second and T = 1 s give a block of 8 passes.
//
// Two more rules size a block:
//
// 1. A render node with no rate yet gets one pass per device that fits the
//    frame.
// 2. A product frame starts from the rate of the same product at the frame
//    before.
//
// With several render nodes, the coordinator node hands out blocks this way:
//
// a. Any render node that asks while the frame has passes gets a block.
//    The block is of the oldest product that has passes to hand out. The
//    coordinator node keeps no passes for another render node.
// b. A product whose passes are all handed out, but not yet folded, holds
//    up no request. The request takes the next product's passes.
// c. Once the frame's passes run out, a request waits.
// d. Once every pass of a product is folded, the coordinator node tells every
//    render node that the product has no pass left.
// e. Once the frame has no pass left, a request waits for the next frame.
// f. A render node that joins mid-run gets the frame in progress, and takes
//    part from that frame on.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <utility>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/identity/network.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::coordinator::run::scripted::BatchOf;
using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::coordinator::run::scripted::StageOf;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

class BlocksTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A block holds the passes that the render node renders in T at its
// measured rate. The render node has 2 devices. Its partial films cost the
// coordinator node nothing, so its T stays at 1 s. The blocks go this way:
//
// 1. The first block holds 2 passes, one per device.
// 2. The first partial film measures 2 passes per second, so the next block
//    holds 2.
// 3. 2 passes in a quarter of a second make 8 per second, so the blocks
//    hold 8.
// 4. A partial film that takes no time leaves the rate as it is.
// 5. The last block holds the 8 passes left.
TEST_F(BlocksTest, SizesABlockToRenderInTAtTheMeasuredRate) {
  CoordinatorNodeRun run(20, 1);
  FakeRenderNode node(run, 2);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 4}));
  run.clock().Advance(std::chrono::milliseconds(250));
  node.SendFilm(frame, 2, 4);
  EXPECT_EQ(node.Ask(frame), (Passes{4, 12}));
  node.SendFilm(frame, 4, 12);
  EXPECT_EQ(node.Ask(frame), (Passes{12, 20}));
  node.SendFilm(frame, 12, 20);
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().films.Value(), 4U);
}

// With no rate yet, the first block holds one pass per device that fits
// the frame. A render node of 3 devices, one of which sits the frame out,
// gets 2 passes.
TEST_F(BlocksTest, AFirstBlockIsOnePassPerDeviceThatFitTheFrame) {
  CoordinatorNodeRun run(4, 1);
  FakeRenderNode node(run, 3, 1);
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

// A block never holds less than one pass. A render node of 1 device takes
// 2.5 s over its first pass, with T = 1 s. It gets blocks of 1 pass.
TEST_F(BlocksTest, HandsOutOnePassAtLeast) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode node(run, 1);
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

// A product frame starts from the rate of the same product at the frame
// before. A render node of 1 device renders 2 passes per second at frame 0,
// with T = 1 s. At frame 1, its first block holds 2 passes, not 1 for its
// one device.
TEST_F(BlocksTest, StartsAProductFrameFromTheRateOfTheFrameBefore) {
  CoordinatorNodeRun run(4, 2);
  FakeRenderNode node(run, 1);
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

// Any render node that asks while the frame has passes gets a block. Two
// render nodes of 1 device each ask in turn, and each gets the next block.
// Their partial films make the frame whole. Once those films fold, the
// coordinator node tells both that the product has no pass left.
TEST_F(BlocksTest, AnyRenderNodeThatAsksGetsABlockWhileTheFrameHasPasses) {
  CoordinatorNodeRun run(3, 1);
  FakeRenderNode first(run, 1, 0, "render-01");
  FakeRenderNode second(run, 1, 0, "render-02");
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
  EXPECT_EQ(figures->render_nodes.at(0).host,
            base::identity::HostName("render-01"));
  EXPECT_EQ(figures->render_nodes.at(1).host,
            base::identity::HostName("render-02"));
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 3U);
  EXPECT_EQ(figures->products.front().films.Value(), 2U);
}

// A request at the frame's end waits for the next frame. The render node
// asks once every pass of the frame is handed out. The coordinator node does
// not answer yet, since a pass handed out may still come back. Once the
// frame's partial films fold, the coordinator node does three things:
//
// 1. It tells the render node that no pass is left.
// 2. It announces the next frame.
// 3. It answers the request with passes of the next frame.
TEST_F(BlocksTest, ARequestAtTheFramesEndWaitsForTheNextFrame) {
  CoordinatorNodeRun run(2, 2);
  FakeRenderNode node(run, 2);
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

// A render node that joins mid-run takes part from the frame in progress.
// It joins while the second of two frames renders. The coordinator node sends
// it that frame in the run, and announces the frame once it accepts the
// render node. The new render node then takes passes of the frame beside
// the first render node.
TEST_F(BlocksTest, ARenderNodeJoiningMidRunTakesPartFromTheCurrentFrame) {
  CoordinatorNodeRun run(4, 2);
  FakeRenderNode first(run, 1, 0, "render-01");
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

  // The first render node holds every pass of frame 1, and has sent none.
  // The second render node joins mid-frame, and its request waits.
  FakeRenderNode second(run, 1, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame.Value(), 1U);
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
  EXPECT_EQ(figures->render_nodes.at(1).commits.front().frame.Value(), 1U);
}

// A render node that joins mid-frame, while passes are left, gets a block
// of the frame in progress at its first request.
TEST_F(BlocksTest, ARenderNodeJoiningMidFrameTakesItsPassesLeft) {
  CoordinatorNodeRun run(4, 1);
  FakeRenderNode first(run, 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));

  FakeRenderNode second(run, 2, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame.Value(), 0U);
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
            contract::film::PassRanges({BatchOf(0, 4)}));
}

// Returns a run of one frame of two products, of `samples` samples per
// pixel each.
std::unique_ptr<CoordinatorNodeRun> TwoProductRun(std::uint32_t samples) {
  auto stage = StageRender::Open(StageOf(samples, 2));
  if (!stage.has_value()) {
    ADD_FAILURE() << stage.error().message();
    return nullptr;
  }
  return std::make_unique<CoordinatorNodeRun>(*std::move(stage), 1);
}

// Returns the product and the passes of `block`, in a form a test can
// compare.
std::pair<std::uint32_t, Passes> Of(const network::protocol::PassBlock& block) {
  return {block.product.product.Value(),
          {block.passes.first.Value(), block.passes.end.Value()}};
}

// A product whose passes are all handed out, and not yet folded, holds up
// no request. The next request takes the next product's passes at once.
// So the render node's devices move on while the first product's partial
// films arrive. The coordinator node ends each product, with an empty block,
// once that product's own partial films fold.
TEST_F(BlocksTest, AProductWithNoPassLeftToHandOutHoldsUpNoRequest) {
  const auto run = TwoProductRun(2);
  ASSERT_NE(run, nullptr);
  FakeRenderNode node(*run, 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{0, 2}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{0, 2}}));
  node.SendPartialFilm(0, 0, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));
  node.SendPartialFilm(0, 1, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// A lost render node's passes of an earlier product go to the next
// request first. The render node that asks has moved on to a later
// product. Its devices go back to the product they left.
TEST_F(BlocksTest, PassesReturnedOfAProductLeftAreHandedOutFirst) {
  const auto run = TwoProductRun(2);
  ASSERT_NE(run, nullptr);
  FakeRenderNode node(*run, 1, 0, "render-01");
  FakeRenderNode lost(*run, 1, 0, "render-02");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  ASSERT_TRUE(lost.Join().has_value());
  ASSERT_EQ(lost.AwaitFrame(), 0U);

  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{0, 1}}));
  EXPECT_EQ(Of(lost.AskProduct(0)), (std::pair{0U, Passes{1, 2}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{0, 1}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{1, 2}}));
  // Every pass is handed out, so the request waits. It waits until the lost
  // render node returns its passes.
  lost.Vanish();
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{1, 2}}));
  node.SendPartialFilm(0, 0, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));
  node.SendPartialFilm(0, 1, 0, 2);
  EXPECT_EQ(Of(node.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// A render node that joins after a product ends learns of that end. It
// missed the product's empty block. The coordinator node sends that empty block
// before the render node's first block.
TEST_F(BlocksTest, ARenderNodeJoiningAfterAProductEndedIsToldOfIt) {
  const auto run = TwoProductRun(1);
  ASSERT_NE(run, nullptr);
  FakeRenderNode first(*run, 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(Of(first.AskProduct(0)), (std::pair{0U, Passes{0, 1}}));
  first.SendPartialFilm(0, 0, 0, 1);
  EXPECT_EQ(Of(first.NextProductBlock()), (std::pair{0U, Passes{0, 0}}));

  FakeRenderNode late(*run, 1, 0, "render-02");
  ASSERT_TRUE(late.Join().has_value());
  ASSERT_EQ(late.AwaitFrame(), 0U);
  EXPECT_EQ(Of(late.AskProduct(0)), (std::pair{0U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductBlock()), (std::pair{1U, Passes{0, 1}}));
  late.SendPartialFilm(0, 1, 0, 1);
  EXPECT_EQ(Of(first.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductBlock()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(late.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

}  // namespace
}  // namespace umbra::coordinator::run
