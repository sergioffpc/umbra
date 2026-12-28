// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) sizes its blocks of
// passes, and which render node gets which passes. The test plays the render
// nodes by hand, over a network in memory, and moves the clock itself
// (tests/coordinator/run/fake_render_node.h).
//
// The size of a block. A block keeps its render node busy for about one film
// interval T, which is 1 s in these tests
// (include/umbra/coordinator/run/film_interval.h). For that, the coordinator
// node needs to know how fast the render node renders. It measures this rate
// from the partial films that come back. The rate is the passes of a partial
// film, divided by the time since the partial film before it, or since the
// first block. The next block then holds
//
//   passes = rate × T, rounded down, at least 1, at most the passes left
//
// For example, a render node that sends back 2 passes after a quarter of a
// second renders 8 passes per second. With T = 1 s, its next block holds 8
// passes. The test chooses the passes of each partial film and moves the clock
// itself, so it knows the size of every block in advance.
//
// Two more rules size a block:
//
// 1. A render node with no rate yet gets one pass per device that fits the
//    frame.
// 2. A product frame starts from the rate of the same product at the frame
//    before.
//
// Who gets which passes:
//
// a. Any render node that asks while the frame has passes to hand out gets a
//    block. The block is of the first product that has passes to hand out. The
//    coordinator node keeps no passes for another render node.
// b. A product whose passes are all handed out, but not yet folded, holds up no
//    request. The request takes the next product's passes.
// c. Once every pass of the frame is handed out, a request waits. A lost render
//    node's passes answer it.
// d. Once every pass of a product is folded, the coordinator node sends every
//    render node an empty block of that product. The empty block says that the
//    product has no pass left.
// e. Once every product is done, the coordinator node announces the next frame.
//    A request that waited is dropped, and the render node asks again.
// f. A render node that joins mid-run gets the frame in progress, and takes
//    part from that frame on.

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "fake_render_node.h"
#include "stage_render.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/image_tiles.h"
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

// The tests of the blocks. The suite initializes StageRender once, before its
// first test.
class BlocksTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A block holds the passes that the render node renders in T at its measured
// rate. The render node has 2 devices. Its partial films cost the coordinator
// node nothing, since the clock stands still while they fold. So its T stays at
// 1 s. The blocks go this way:
//
// 1. The first block holds 2 passes, one per device.
// 2. The first partial film brings 2 passes after 1 s. That is 2 passes per
//    second, so the next block holds 2.
// 3. The second brings 2 passes after a quarter of a second. That is 8 passes
//    per second, so the next block holds 8.
// 4. The third comes at the same instant as the second. A time of zero gives no
//    rate, so the rate stays at 8.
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

// A run on GPUs hands out zones of 256 image tiles, and a block holds the
// passes of one zone that make as much work as the passes of the whole image
// that the rule gives. The image is 32 × 16 image tiles, so 2 zones, each half
// of it. A render node of 1 device gets:
//
// 1. With no rate yet, 1 pass of the whole image: 2 passes of the first zone.
// 2. Its partial film brings those after 1 s, half of the image's 2 passes.
//    That is 1 pass of the image per second, so with T = 1 s the next block
//    holds 1 pass of the image, again 2 of a zone.
// 3. Once the first zone has all its 4 passes, the next block is of the second
//    zone.
TEST_F(BlocksTest, AGpuBlockHoldsAsMuchWorkInAZoneAsInTheWholeImage) {
  constexpr std::uint32_t kSamples = 4;
  constexpr scripted::Resolution kImage{.width = 32 * 16, .height = 16 * 16};
  auto stage = StageRender::Open(StageOf(kSamples, 1, kImage));
  ASSERT_TRUE(stage.has_value()) << stage.error().message();
  CoordinatorNodeRun run(*std::move(stage), 1);
  FakeRenderNode node(run, 1);
  node.SetPixels(std::size_t{kImage.width} * kImage.height);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();
  const auto zone = [](std::uint32_t first, std::uint32_t end) {
    return contract::product::Zone{
        .first = base::quantity::ImageTileIndex(first),
        .end = base::quantity::ImageTileIndex(end),
    };
  };
  const auto film = [&](contract::product::Zone of, std::uint32_t first,
                        std::uint32_t end) {
    node.SendZonesFilm(frame,
                       contract::film::ZonePasses(
                           of, contract::film::PassRanges{BatchOf(first, end)}),
                       static_cast<float>(end));
  };

  network::protocol::PassBlock block = node.AskProduct(frame);
  EXPECT_EQ(block.zone, zone(0, 256));
  EXPECT_EQ(Passes(block.passes.first.Value(), block.passes.end.Value()),
            (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  film(zone(0, 256), 0, 2);
  block = node.AskProduct(frame);
  EXPECT_EQ(block.zone, zone(0, 256));
  EXPECT_EQ(Passes(block.passes.first.Value(), block.passes.end.Value()),
            (Passes{2, 4}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  film(zone(0, 256), 2, 4);
  block = node.AskProduct(frame);
  EXPECT_EQ(block.zone, zone(256, 512));
  EXPECT_EQ(Passes(block.passes.first.Value(), block.passes.end.Value()),
            (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  film(zone(256, 512), 0, 2);
  block = node.AskProduct(frame);
  EXPECT_EQ(block.zone, zone(256, 512));
  EXPECT_EQ(Passes(block.passes.first.Value(), block.passes.end.Value()),
            (Passes{2, 4}));
  film(zone(256, 512), 2, 4);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
}

// A block never holds less than one pass. A render node of 1 device takes 2.5 s
// over its first pass. That is 0.4 passes per second, which over T = 1 s is
// less than one pass. It gets blocks of 1 pass.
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

// Any render node that asks while the frame has passes gets a block. Two render
// nodes of 1 device each ask, the second one twice, and each request gets the
// next pass. Their partial films make the frame whole. Once those films fold,
// the coordinator node tells both that the product has no pass left.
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

// A request at the frame's end waits. The render node asks once every pass of
// the frame is handed out. The coordinator node does not answer yet, since a
// pass handed out may still come back. Once the frame's partial film folds:
//
// 1. The coordinator node tells the render node that no pass is left.
// 2. It announces the next frame, and drops the request of the frame before.
// 3. The render node asks again, and gets passes of the next frame.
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

// A render node that joins mid-run takes part from the frame in progress. It
// joins while the second of two frames renders. The run it receives names that
// frame, and the coordinator node announces the frame once it accepts the
// render node. The first render node already holds every pass, so the new one's
// request waits. It gets no pass, only the empty block that ends the product.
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

  // The first render node holds every pass of frame 1, and has sent none back.
  // The second render node joins now, and its request waits.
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
  EXPECT_EQ(scripted::OneZone(figures->products.front().folded),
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

// A product whose passes are all handed out, and not yet folded, holds up no
// request. The next request takes the next product's passes at once. So a
// render node's devices move on while the first product's partial films arrive.
// Each product ends on its own, with an empty block, once its own partial films
// fold.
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

// The passes that return go first, even when they are of an earlier product.
// Two render nodes share the first product. One of them moves on to the second
// product, and the other is lost. The next request gets the first product's
// pass that the lost render node held.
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
  // Every pass is handed out. Only the pass that the lost render node held can
  // answer the next request.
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

// The zones of a run on CPU devices. Each zone holds every pass left of its
// image tiles, and the coordinator node sizes it by the image tiles it holds.

// A run on CPU devices of one product of `samples` samples per pixel, whose
// image is one row of `image_tiles` image tiles of kImageTileSize.
std::unique_ptr<CoordinatorNodeRun> CpuRowRun(std::uint32_t samples,
                                              std::uint32_t image_tiles) {
  const scripted::Resolution row{.width = image_tiles * 16, .height = 16};
  auto stage = StageRender::Open(StageOf(samples, 1, row));
  if (!stage.has_value()) {
    ADD_FAILURE() << stage.error().message();
    return nullptr;
  }
  return std::make_unique<CoordinatorNodeRun>(
      *std::move(stage), 1, Cluster::kNo, [](RunRequest& request) {
        request.kind = contract::metric::DeviceKind::kCpu;
      });
}

// A render node of `run`, of one device, on `host`, that renders a row of
// `image_tiles` image tiles, and has joined the run's first frame.
std::unique_ptr<FakeRenderNode> RowNode(CoordinatorNodeRun& run,
                                        std::uint32_t image_tiles,
                                        std::string host) {
  auto node = std::make_unique<FakeRenderNode>(run, 1, 0, std::move(host));
  node->SetPixels(std::size_t{image_tiles} * 16 * 16);
  EXPECT_TRUE(node->Join().has_value());
  EXPECT_EQ(node->AwaitFrame(), 0U);
  return node;
}

// The image tiles [first, end) of a block, in a form a test can compare.
using ImageTiles = std::pair<std::uint32_t, std::uint32_t>;

// Returns the image tiles of `block`.
ImageTiles TilesOf(const network::protocol::PassBlock& block) {
  return {block.zone.first.Value(), block.zone.end.Value()};
}

// The passes [first, end) of the image tiles [first_tile, end_tile).
contract::film::ZonePasses TilePasses(std::uint32_t first_tile,
                                      std::uint32_t end_tile,
                                      std::uint32_t first, std::uint32_t end) {
  return {{.first = base::quantity::ImageTileIndex(first_tile),
           .end = base::quantity::ImageTileIndex(end_tile)},
          contract::film::PassRanges{BatchOf(first, end)}};
}

// A zone holds the image tiles that the render node renders in T at its
// measured rate, with all their passes. The rate counts passes of the whole
// image: a pass of a tenth of the image is a tenth of a pass. Here the image is
// 1000 image tiles of 4 passes, and T is 1 s.
//
// 1. With no rate, the first zone holds 64 image tiles.
// 2. They are sky, and their film comes after 0.1 s: 64 × 4 / 1000 = 0.256
//    passes, so 2.56 passes per second. In T, that is 2.56 × 1000 = 2560
//    passes of image tiles, so 640 image tiles of 4 passes.
// 3. They are foliage, and their film comes after 4 s: 2.56 passes, so 0.64
//    passes per second. The next zone holds 160 image tiles.
// 4. The last zone holds the 136 image tiles left.
TEST_F(BlocksTest, SizesAZoneByTheRateOfTheImageTilesBefore) {
  constexpr std::uint32_t kImageTiles = 1000;
  const auto run = CpuRowRun(4, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  const network::protocol::PassBlock first = node->AskProduct(0);
  EXPECT_EQ(TilesOf(first), (ImageTiles{0, 64}));
  EXPECT_EQ(Of(first).second, (Passes{0, 4}));
  run->clock().Advance(std::chrono::milliseconds(100));
  node->SendZonesFilm(0, TilePasses(0, 64, 0, 4), 4.0F);
  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{64, 704}));
  run->clock().Advance(std::chrono::milliseconds(4000));
  node->SendZonesFilm(0, TilePasses(64, 704, 0, 4), 4.0F);
  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{704, 864}));
  node->SendZonesFilm(0, TilePasses(704, 864, 0, 4), 4.0F);
  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{864, 1000}));
  node->SendZonesFilm(0, TilePasses(864, 1000, 0, 4), 4.0F);
  EXPECT_TRUE(node->NextBlock().IsEmpty());

  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 4U);
}

// Two render nodes share the zones by their rates, the zones shrink towards
// the end of the product, and the faster render node gets the last ones. The
// image is 256 image tiles of 16 passes, and T is 1 s.
//
// - Both start with 64 image tiles. After 1 s, the slow one sends 4 passes of
//   its zone, 1 pass of the whole image, so 1 pass per second. Its next zone
//   holds what it renders in T, 256 passes of image tiles, so 16 image tiles.
//   The other render node has no rate yet, so the share, L / (2 · 2) of the
//   L = 2048 passes of image tiles left, is no less.
// - The fast one sends all 16 passes of its zone, 4 passes of the whole image,
//   so 4 passes per second.
// - Each zone is then at most half of the render node's share of what is left,
//   L · r / (2 · (r + R)), with r the render node's rate and R the other's: a
//   tenth of L for the slow one, and four tenths for the fast one. Of the 1792
//   passes left, the fast one gets ⌈716.8⌉ = 717, so 44 image tiles of 16
//   passes. Of the 1088 left, the slow one gets ⌈108.8⌉, 6 image tiles.
// - A render node whose share is less than one image tile, and that is not the
//   fastest, gets none. Its request waits. Of 112 passes left, the slow one's
//   share is 11.2 passes, less than 16, so the fast one renders the last 7
//   image tiles. Its zones shrink to one image tile.
TEST_F(BlocksTest, ZonesFollowTheRatesAndShrinkAndTheFastestEndsTheProduct) {
  constexpr std::uint32_t kImageTiles = 256;
  const auto run = CpuRowRun(16, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto fast = RowNode(*run, kImageTiles, "render-01");
  const auto slow = RowNode(*run, kImageTiles, "render-02");

  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{0, 64}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{64, 128}));
  run->clock().Advance(std::chrono::milliseconds(1000));
  slow->SendZonesFilm(0, TilePasses(64, 128, 0, 4), 4.0F);
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{128, 144}));
  fast->SendZonesFilm(0, TilePasses(0, 64, 0, 16), 16.0F);

  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{144, 188}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{188, 194}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{194, 218}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{218, 221}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{221, 235}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{235, 237}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{237, 244}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{244, 245}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{245, 249}));
  // The slow render node's share is less than one image tile: it waits.
  slow->AskOnly(0);
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{249, 251}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{251, 253}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{253, 254}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{254, 255}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{255, 256}));

  // Every film folds, and the product ends.
  contract::film::ZonePasses fast_rest = TilePasses(144, 188, 0, 16);
  for (const ImageTiles tiles : {ImageTiles{194, 218}, ImageTiles{221, 235},
                                 ImageTiles{237, 244}, ImageTiles{245, 256}}) {
    fast_rest.Add(TilePasses(tiles.first, tiles.second, 0, 16));
  }
  fast->SendZonesFilm(0, fast_rest, 16.0F);
  contract::film::ZonePasses slow_rest = TilePasses(64, 128, 4, 16);
  for (const ImageTiles tiles :
       {ImageTiles{128, 144}, ImageTiles{188, 194}, ImageTiles{218, 221},
        ImageTiles{235, 237}, ImageTiles{244, 245}}) {
    slow_rest.Add(TilePasses(tiles.first, tiles.second, 0, 16));
  }
  slow->SendZonesFilm(0, slow_rest, 16.0F);
  EXPECT_TRUE(fast->NextBlock().IsEmpty());
  EXPECT_TRUE(slow->NextBlock().IsEmpty());
  EXPECT_EQ(fast->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(slow->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 16U);
}

}  // namespace
}  // namespace umbra::coordinator::run
