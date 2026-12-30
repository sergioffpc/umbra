// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node
// (include/umbra/coordinator/run/coordinator_node.h) sizes its zones of image
// tiles, and which render node gets which image tiles. The test plays the
// render nodes by hand, over a network in memory, and moves the clock itself
// (tests/coordinator/run/fake_render_node.h).
//
// A zone is a run of image tiles, handed out with every pass left of them. Its
// size keeps its render node busy for about one film interval T, which is 1 s
// in these tests (include/umbra/coordinator/run/film_interval.h). For that,
// the coordinator node needs to know how fast the render node renders. It
// measures this rate from the partial films that come back. The rate is the
// passes of the whole image that a partial film holds, divided by the time
// since the partial film before it, or since the first zone. A film of a tenth
// of the image's image tiles, with 4 passes each, holds 0.4 passes of the
// image. The next zone then holds
//
//   work = rate × T × image tiles of the image, in passes of image tiles
//
// so as many image tiles as that work covers, at least one. The test chooses
// the passes of each partial film and moves the clock itself, so it knows the
// size of every zone in advance.
//
// Three more rules size a zone:
//
// 1. A render node with no rate yet gets 64 image tiles in a run on CPU
//    devices, and 256 in a run on GPUs.
// 2. A product frame starts from the rate of the same product at the frame
//    before.
// 3. Beside other render nodes that have committed the frame, a zone holds at
//    most the render node's share by rate of the passes left
//    (include/umbra/contract/pass/share_by_rate.h). It still holds one image
//    tile at least.
// 4. A zone of a render node with a rate never holds more than the work of T,
//    whatever is left, and the slower of two render nodes gets the smaller
//    zone.
//
// Who gets which image tiles:
//
// a. Any render node that asks while the frame has image tiles to hand out
//    gets a zone. The zone is of the first product that has image tiles to
//    hand out. The coordinator node keeps none for another render node.
// b. A product whose image tiles are all handed out, but not yet folded, holds
//    up no request. The request takes the next product's image tiles.
// c. Once every image tile of the frame is handed out, a request waits. A lost
//    render node's image tiles answer it.
// d. Once every pass of a product is folded, the coordinator node sends every
//    render node an empty zone of that product. The empty zone says that the
//    product has no pass left.
// e. Once every product is done, the coordinator node announces the next frame.
//    A request that waited is dropped, and the render node asks again.
// f. A render node that joins mid-run gets the frame in progress, and takes
//    part from that frame on.

#include <gtest/gtest.h>

#include <array>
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
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::coordinator::run::scripted::CoordinatorNodeRun;
using ::umbra::coordinator::run::scripted::FakeRenderNode;
using ::umbra::coordinator::run::scripted::ImageTiles;
using ::umbra::coordinator::run::scripted::Passes;
using ::umbra::coordinator::run::scripted::PassesOf;
using ::umbra::coordinator::run::scripted::RowNode;
using ::umbra::coordinator::run::scripted::RowRun;
using ::umbra::coordinator::run::scripted::StageOf;
using ::umbra::coordinator::run::scripted::TilePasses;
using ::umbra::coordinator::run::scripted::TilesOf;
using ::umbra::network::transport::MessageKind;
using ::umbra::render::frontend::session::StageRender;

// The tests of the zones. The suite initializes StageRender once, before its
// first test.
class ZonesTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A run on GPUs sizes its zones as a run on CPU devices does, by the rate of
// the render node. Its first zone holds 256 image tiles, enough to fill the
// wave of a GPU. The image is 512 image tiles of 4 passes. The first zone's
// film comes after 1 s: 256 × 4 / 512 = 2 passes of the image per second. The
// next zone holds 2 × 512 = 1024 passes of image tiles, the 256 image tiles
// left.
TEST_F(ZonesTest, AGpuRunSizesItsZonesByTheRate) {
  constexpr std::uint32_t kImageTiles = 512;
  const auto run = RowRun(4, kImageTiles, contract::metric::DeviceKind::kGpu);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  const network::protocol::HandedZone first = node->AskProduct(0);
  EXPECT_EQ(TilesOf(first), (ImageTiles{0, 256}));
  EXPECT_EQ(PassesOf(first), (Passes{0, 4}));
  run->clock().Advance(std::chrono::milliseconds(1000));
  node->SendZonesFilm(0, TilePasses(0, 256, 0, 4), 4.0F);
  const network::protocol::HandedZone second = node->AskProduct(0);
  EXPECT_EQ(TilesOf(second), (ImageTiles{256, 512}));
  EXPECT_EQ(PassesOf(second), (Passes{0, 4}));
  node->SendZonesFilm(0, TilePasses(256, 512, 0, 4), 4.0F);
  EXPECT_TRUE(node->NextZone().IsEmpty());
  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run->Result().has_value());
}

// A zone never holds less than one image tile. The image is 66 image tiles of
// 64 passes. The render node's film of the first pass of its first zone comes
// after 2.5 s: 64 / 66 passes of the image in 2.5 s, which over T = 1 s is
// 64 / 2.5 = 25.6 passes of image tiles, less than the 64 of one image tile.
// It gets zones of 1 image tile. The image tiles of its first zone, whose
// other passes it still holds, are not handed out again.
TEST_F(ZonesTest, HandsOutOneImageTileAtLeast) {
  constexpr std::uint32_t kImageTiles = 66;
  const auto run = RowRun(64, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{0, 64}));
  run->clock().Advance(std::chrono::milliseconds(2500));
  node->SendZonesFilm(0, TilePasses(0, 64, 0, 1), 1.0F);
  const network::protocol::HandedZone second = node->AskProduct(0);
  EXPECT_EQ(TilesOf(second), (ImageTiles{64, 65}));
  EXPECT_EQ(PassesOf(second), (Passes{0, 64}));
  contract::film::ZonePasses rest = TilePasses(0, 64, 1, 64);
  rest.Add(TilePasses(64, 65, 0, 64));
  node->SendZonesFilm(0, rest, 64.0F);
  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{65, 66}));
  node->SendZonesFilm(0, TilePasses(65, 66, 0, 64), 64.0F);
  EXPECT_TRUE(node->NextZone().IsEmpty());

  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// A product frame starts from the rate of the same product at the frame
// before. The image is 128 image tiles of 1 pass. At frame 0, the first zone
// holds 64 image tiles, whose film comes after 0.5 s: 1 pass of the image per
// second, so 128 passes of image tiles in T = 1 s. At frame 1, the first zone
// holds the whole image, not 64 image tiles.
TEST_F(ZonesTest, StartsAProductFrameFromTheRateOfTheFrameBefore) {
  constexpr std::uint32_t kImageTiles = 128;
  const auto run =
      RowRun(1, kImageTiles, contract::metric::DeviceKind::kCpu, 2);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{0, 64}));
  run->clock().Advance(std::chrono::milliseconds(500));
  node->SendZonesFilm(0, TilePasses(0, 64, 0, 1), 1.0F);
  EXPECT_EQ(TilesOf(node->AskProduct(0)), (ImageTiles{64, 128}));
  node->SendZonesFilm(0, TilePasses(64, 128, 0, 1), 1.0F);
  EXPECT_TRUE(node->NextZone().IsEmpty());

  EXPECT_EQ(node->AwaitFrame(), 1U);
  EXPECT_EQ(TilesOf(node->AskProduct(1)), (ImageTiles{0, 128}));
  node->SendZonesFilm(1, TilePasses(0, 128, 0, 1), 1.0F);
  EXPECT_TRUE(node->NextZone().IsEmpty());

  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// Any render node that asks while the frame has image tiles gets a zone. Two
// render nodes of 1 device each ask, the second one twice, and each request
// gets the next 64 image tiles, with their 3 passes. Their partial films make
// the frame whole. Once those films fold, the coordinator node tells both
// that the product has no pass left.
TEST_F(ZonesTest, AnyRenderNodeThatAsksGetsAZoneWhileTheFrameHasImageTiles) {
  constexpr std::uint32_t kImageTiles = 192;
  const auto run = RowRun(3, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto first = RowNode(*run, kImageTiles, "render-01");
  const auto second = RowNode(*run, kImageTiles, "render-02");

  EXPECT_EQ(TilesOf(first->AskProduct(0)), (ImageTiles{0, 64}));
  EXPECT_EQ(TilesOf(second->AskProduct(0)), (ImageTiles{64, 128}));
  EXPECT_EQ(TilesOf(second->AskProduct(0)), (ImageTiles{128, 192}));
  first->SendZonesFilm(0, TilePasses(0, 64, 0, 3), 3.0F);
  second->SendZonesFilm(0, TilePasses(64, 192, 0, 3), 3.0F);
  EXPECT_TRUE(second->NextZone().IsEmpty());
  EXPECT_TRUE(first->NextZone().IsEmpty());

  EXPECT_EQ(first->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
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

// A request at the frame's end waits. The render node asks once every image
// tile of the frame is handed out. The coordinator node does not answer yet,
// since a pass handed out may still come back. Once the frame's partial film
// folds:
//
// 1. The coordinator node tells the render node that no pass is left.
// 2. It announces the next frame, and drops the request of the frame before.
// 3. The render node asks again, and gets passes of the next frame.
TEST_F(ZonesTest, ARequestAtTheFramesEndWaitsForTheNextFrame) {
  CoordinatorNodeRun run(2, 2);
  FakeRenderNode node(run, 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 2}));

  node.AskOnly(0);
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 0, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());

  EXPECT_EQ(node.AwaitFrame(), 1U);
  EXPECT_EQ(node.Ask(1), (Passes{0, 2}));
  node.SendFilm(1, 0, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// A render node that joins mid-run takes part from the frame in progress. It
// joins while the second of two frames renders. The run it receives names that
// frame, and the coordinator node announces the frame once it accepts the
// render node. The first render node already holds every pass, so the new one's
// request waits. It gets no pass, only the empty zone that ends the product.
TEST_F(ZonesTest, ARenderNodeJoiningMidRunTakesPartFromTheCurrentFrame) {
  CoordinatorNodeRun run(4, 2);
  FakeRenderNode first(run, 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 4}));
  first.SendFilm(0, 0, 4);
  EXPECT_TRUE(first.NextZone().IsEmpty());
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
  EXPECT_TRUE(first.NextZone().IsEmpty());
  EXPECT_TRUE(second.NextZone().IsEmpty());

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.size(), 1U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.front().frame.Value(), 1U);
}

// A render node that joins mid-frame, while image tiles are left, gets a zone
// of the frame in progress at its first request. The image is 128 image tiles
// of 4 passes.
TEST_F(ZonesTest, ARenderNodeJoiningMidFrameTakesTheImageTilesLeft) {
  constexpr std::uint32_t kImageTiles = 128;
  const auto run = RowRun(4, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto first = RowNode(*run, kImageTiles, "render-01");
  EXPECT_EQ(TilesOf(first->AskProduct(0)), (ImageTiles{0, 64}));

  FakeRenderNode second(*run, 2, 0, "render-02");
  second.SetResolution({.width = kImageTiles * 16, .height = 16});
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame.Value(), 0U);
  ASSERT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(TilesOf(second.AskProduct(0)), (ImageTiles{64, 128}));
  first->SendZonesFilm(0, TilePasses(0, 64, 0, 4), 4.0F);
  second.SendZonesFilm(0, TilePasses(64, 128, 0, 4), 4.0F);
  EXPECT_TRUE(first->NextZone().IsEmpty());
  EXPECT_TRUE(second.NextZone().IsEmpty());

  EXPECT_EQ(first->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded, TilePasses(0, kImageTiles, 0, 4));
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

// Returns the product and the passes of `taken`, in a form a test can
// compare.
std::pair<std::uint32_t, Passes> Of(
    const network::protocol::HandedZone& taken) {
  return {taken.product.product.Value(),
          {taken.passes.first.Value(), taken.passes.end.Value()}};
}

// A product whose passes are all handed out, and not yet folded, holds up no
// request. The next request takes the next product's passes at once. So a
// render node's devices move on while the first product's partial films arrive.
// Each product ends on its own, with an empty zone, once its own partial films
// fold.
TEST_F(ZonesTest, AProductWithNoPassLeftToHandOutHoldsUpNoRequest) {
  const auto run = TwoProductRun(2);
  ASSERT_NE(run, nullptr);
  FakeRenderNode node(*run, 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);

  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{0U, Passes{0, 2}}));
  EXPECT_EQ(Of(node.AskProduct(0)), (std::pair{1U, Passes{0, 2}}));
  node.SendPartialFilm(0, 0, 0, 2);
  EXPECT_EQ(Of(node.NextProductZone()), (std::pair{0U, Passes{0, 0}}));
  node.SendPartialFilm(0, 1, 0, 2);
  EXPECT_EQ(Of(node.NextProductZone()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// The image tiles that return go first, even when they are of an earlier
// product. The image is 128 image tiles of 2 passes. Two render nodes share
// the first product. One of them moves on to the second product, and the other
// is lost. The next request gets the first product's image tiles that the lost
// render node held.
TEST_F(ZonesTest, ImageTilesReturnedOfAProductLeftAreHandedOutFirst) {
  constexpr std::uint32_t kImageTiles = 128;
  const auto run =
      RowRun(2, kImageTiles, contract::metric::DeviceKind::kCpu, 1, 2);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");
  const auto lost = RowNode(*run, kImageTiles, "render-02");

  const auto zone_of = [](const network::protocol::HandedZone& taken) {
    return std::pair{taken.product.product.Value(), TilesOf(taken)};
  };
  EXPECT_EQ(zone_of(node->AskProduct(0)), (std::pair{0U, ImageTiles{0, 64}}));
  EXPECT_EQ(zone_of(lost->AskProduct(0)), (std::pair{0U, ImageTiles{64, 128}}));
  EXPECT_EQ(zone_of(node->AskProduct(0)), (std::pair{1U, ImageTiles{0, 64}}));
  EXPECT_EQ(zone_of(node->AskProduct(0)), (std::pair{1U, ImageTiles{64, 128}}));
  // Every image tile is handed out. Only the image tiles that the lost render
  // node held can answer the next request.
  lost->Vanish();
  EXPECT_EQ(zone_of(node->AskProduct(0)), (std::pair{0U, ImageTiles{64, 128}}));
  node->SendZonesFilm(0, TilePasses(0, kImageTiles, 0, 2), 2.0F, 0);
  EXPECT_TRUE(node->NextProductZone().passes.IsEmpty());
  node->SendZonesFilm(0, TilePasses(0, kImageTiles, 0, 2), 2.0F, 1);
  EXPECT_TRUE(node->NextProductZone().passes.IsEmpty());
  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
}

// A render node that joins after a product ends learns of that end. It
// missed the product's empty zone. The coordinator node sends that empty zone
// before the render node's first zone.
TEST_F(ZonesTest, ARenderNodeJoiningAfterAProductEndedIsToldOfIt) {
  const auto run = TwoProductRun(1);
  ASSERT_NE(run, nullptr);
  FakeRenderNode first(*run, 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(Of(first.AskProduct(0)), (std::pair{0U, Passes{0, 1}}));
  first.SendPartialFilm(0, 0, 0, 1);
  EXPECT_EQ(Of(first.NextProductZone()), (std::pair{0U, Passes{0, 0}}));

  FakeRenderNode late(*run, 1, 0, "render-02");
  ASSERT_TRUE(late.Join().has_value());
  ASSERT_EQ(late.AwaitFrame(), 0U);
  EXPECT_EQ(Of(late.AskProduct(0)), (std::pair{0U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductZone()), (std::pair{1U, Passes{0, 1}}));
  late.SendPartialFilm(0, 1, 0, 1);
  EXPECT_EQ(Of(first.NextProductZone()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(Of(late.NextProductZone()), (std::pair{1U, Passes{0, 0}}));
  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(late.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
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
TEST_F(ZonesTest, SizesAZoneByTheRateOfTheImageTilesBefore) {
  constexpr std::uint32_t kImageTiles = 1000;
  const auto run = RowRun(4, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto node = RowNode(*run, kImageTiles, "render-01");

  const network::protocol::HandedZone first = node->AskProduct(0);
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
  EXPECT_TRUE(node->NextZone().IsEmpty());

  EXPECT_EQ(node->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 4U);
}

// A render node takes a share of a frame once it has committed the frame. The
// image is 128 image tiles of 4 passes, 512 passes of image tiles, and T is
// 1 s.
//
// Beside other render nodes, a zone holds at most half of the render node's
// share of the L passes of image tiles left, with r its rate and R the rates
// of the others added up (src/coordinator/run/frame_passes.h):
//
//   half of the share = L · r / (2 · (r + R))
//
// - At frame 0, each render node gets 64 image tiles. After 1 s, the fast one
//   sends all 4 passes of its zone, 2 passes of the whole image, so 2 passes
//   per second. The slow one sends 1 pass of its zone, half a pass of the
//   whole image, so 0.5 passes per second. It then sends the 3 passes left of
//   its zone. The clock stands still since its first film, so this film
//   measures no rate, and the frame ends.
// - At frame 1, the slow one commits and asks while the fast one is still
//   committing. No other render node renders the frame yet, so the zone holds
//   what the slow one renders in T: 0.5 × 128 = 64 passes of image tiles, so
//   16 image tiles. Beside the fast one, half of its share is
//   512 × 0.5 / 5 = 51.2 passes, which is 13 image tiles.
// - The fast one commits, and each zone is then at most half of the render
//   node's share. Of the 448 passes left, the fast one gets
//   ⌈448 × 2 / 5⌉ = 180, so 45 image tiles. Of the 268 left, the slow one
//   gets ⌈268 × 0.5 / 5⌉ = 27, so 6 image tiles.
// - The fast one takes the image tiles left, zone by zone.
TEST_F(ZonesTest, ARenderNodeTakesAShareOnceItHasCommittedTheFrame) {
  constexpr std::uint32_t kImageTiles = 128;
  const auto run =
      RowRun(4, kImageTiles, contract::metric::DeviceKind::kCpu, 2);
  ASSERT_NE(run, nullptr);
  const auto fast = RowNode(*run, kImageTiles, "render-01");
  const auto slow = RowNode(*run, kImageTiles, "render-02");

  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{0, 64}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{64, 128}));
  run->clock().Advance(std::chrono::milliseconds(1000));
  fast->SendZonesFilm(0, TilePasses(0, 64, 0, 4), 4.0F);
  slow->SendZonesFilm(0, TilePasses(64, 128, 0, 1), 1.0F);
  slow->SendZonesFilm(0, TilePasses(64, 128, 1, 4), 3.0F);
  EXPECT_TRUE(fast->NextZone().IsEmpty());
  EXPECT_TRUE(slow->NextZone().IsEmpty());

  // The slow render node has committed frame 1, and the fast one has not.
  EXPECT_EQ(slow->AwaitFrame(), 1U);
  EXPECT_EQ(TilesOf(slow->AskProduct(1)), (ImageTiles{0, 16}));
  EXPECT_EQ(fast->AwaitFrame(), 1U);
  EXPECT_EQ(TilesOf(fast->AskProduct(1)), (ImageTiles{16, 61}));
  EXPECT_EQ(TilesOf(slow->AskProduct(1)), (ImageTiles{61, 67}));

  contract::film::ZonePasses fast_rest = TilePasses(16, 61, 0, 4);
  for (std::uint32_t handed = 67; handed < kImageTiles;) {
    const ImageTiles tiles = TilesOf(fast->AskProduct(1));
    ASSERT_EQ(tiles.first, handed);
    ASSERT_GT(tiles.second, handed);
    fast_rest.Add(TilePasses(tiles.first, tiles.second, 0, 4));
    handed = tiles.second;
  }
  fast->SendZonesFilm(1, fast_rest, 4.0F);
  contract::film::ZonePasses slow_rest = TilePasses(0, 16, 0, 4);
  slow_rest.Add(TilePasses(61, 67, 0, 4));
  slow->SendZonesFilm(1, slow_rest, 4.0F);
  EXPECT_TRUE(fast->NextZone().IsEmpty());
  EXPECT_TRUE(slow->NextZone().IsEmpty());
  EXPECT_EQ(fast->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(slow->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 4U);
}

// Two render nodes share the zones by their rates, the zones shrink towards
// the end of the product, and a render node that asks gets a zone, the last
// one included. The image is 256 image tiles of 16 passes, and T is 1 s.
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
// - A zone holds one image tile at least, whatever the share. Of 112 passes
//   left, the slow one's share is 11.2 passes, less than the 16 of an image
//   tile, and it gets one image tile at once. The slow one also gets the last
//   image tile of the product, since it is the one that asks.
TEST_F(ZonesTest,
       ZonesFollowTheRatesAndShrinkAndAnyRenderNodeTakesTheLastImageTile) {
  constexpr std::uint32_t kImageTiles = 256;
  const auto run = RowRun(16, kImageTiles);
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
  // The slow render node's share is less than one image tile: it gets one.
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{249, 250}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{250, 252}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{252, 253}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{253, 254}));
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{254, 255}));
  // The last image tile goes to the slow render node, which asks for it.
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{255, 256}));

  // Every film folds, and the product ends.
  contract::film::ZonePasses fast_rest = TilePasses(144, 188, 0, 16);
  for (const ImageTiles tiles :
       {ImageTiles{194, 218}, ImageTiles{221, 235}, ImageTiles{237, 244},
        ImageTiles{245, 249}, ImageTiles{250, 252}, ImageTiles{253, 255}}) {
    fast_rest.Add(TilePasses(tiles.first, tiles.second, 0, 16));
  }
  fast->SendZonesFilm(0, fast_rest, 16.0F);
  contract::film::ZonePasses slow_rest = TilePasses(64, 128, 4, 16);
  for (const ImageTiles tiles :
       {ImageTiles{128, 144}, ImageTiles{188, 194}, ImageTiles{218, 221},
        ImageTiles{235, 237}, ImageTiles{244, 245}, ImageTiles{249, 250},
        ImageTiles{252, 253}, ImageTiles{255, 256}}) {
    slow_rest.Add(TilePasses(tiles.first, tiles.second, 0, 16));
  }
  slow->SendZonesFilm(0, slow_rest, 16.0F);
  EXPECT_TRUE(fast->NextZone().IsEmpty());
  EXPECT_TRUE(slow->NextZone().IsEmpty());
  EXPECT_EQ(fast->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(slow->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 16U);
}

// A zone of a render node with a rate holds at most the work of its film
// interval T, whatever is left of the product. The image is 1024 image tiles
// of 4 passes, and T is 1 s. Two render nodes start with 64 image tiles each,
// and send them after 1 s: a quarter of a pass of the image per second each.
// In T, that is 256 passes of image tiles, so 64 image tiles.
//
// - With much left, the share is more than the work of T. Of the 3584 passes
//   of image tiles left, a quarter is 896. The zone holds the 64 image tiles
//   of T.
// - With little left, the share is less. Once 192 image tiles are left, with
//   768 passes, a quarter is 192 passes, so 48 image tiles.
//
// So no zone holds more than 64 image tiles, from the first to the last.
TEST_F(ZonesTest, AZoneOfARenderNodeWithARateHoldsAtMostItsTOfWork) {
  constexpr std::uint32_t kImageTiles = 1024;
  constexpr std::uint32_t kImageTilesInT = 64;
  const auto run = RowRun(4, kImageTiles);
  ASSERT_NE(run, nullptr);
  const auto first = RowNode(*run, kImageTiles, "render-01");
  const auto second = RowNode(*run, kImageTiles, "render-02");

  EXPECT_EQ(TilesOf(first->AskProduct(0)), (ImageTiles{0, 64}));
  EXPECT_EQ(TilesOf(second->AskProduct(0)), (ImageTiles{64, 128}));
  run->clock().Advance(std::chrono::milliseconds(1000));
  first->SendZonesFilm(0, TilePasses(0, 64, 0, 4), 4.0F);
  second->SendZonesFilm(0, TilePasses(64, 128, 0, 4), 4.0F);

  // Much is left: each zone holds the work of T, and no more.
  EXPECT_EQ(TilesOf(first->AskProduct(0)), (ImageTiles{128, 192}));
  EXPECT_EQ(TilesOf(second->AskProduct(0)), (ImageTiles{192, 256}));

  // The render nodes ask in turn until every image tile is handed out. `ask`
  // hands the next zone to the render node whose turn it is, and keeps its
  // passes for that render node's last film.
  std::array<contract::film::ZonePasses, 2> rest{TilePasses(128, 192, 0, 4),
                                                 TilePasses(192, 256, 0, 4)};
  const std::array<FakeRenderNode*, 2> nodes{first.get(), second.get()};
  std::size_t turn = 0;
  const auto ask = [&] {
    const ImageTiles tiles = TilesOf(nodes.at(turn % 2)->AskProduct(0));
    rest.at(turn % 2).Add(TilePasses(tiles.first, tiles.second, 0, 4));
    ++turn;
    return tiles;
  };

  // While 256 image tiles or more are left, a quarter of the passes left is
  // the work of T or more: every zone holds the 64 image tiles of T.
  for (std::uint32_t handed = 256; handed < 832; handed += kImageTilesInT) {
    ASSERT_EQ(ask(), (ImageTiles{handed, handed + kImageTilesInT}));
  }

  // Little is left: 192 image tiles, with 768 passes of image tiles. A
  // quarter of those are 192 passes, so 48 image tiles, less than T's 64.
  ASSERT_EQ(ask(), (ImageTiles{832, 880}));

  // The share shrinks with what is left, down to the last image tile.
  for (std::uint32_t handed = 880; handed < kImageTiles;) {
    const ImageTiles tiles = ask();
    ASSERT_EQ(tiles.first, handed);
    ASSERT_GT(tiles.second, handed);
    EXPECT_LT(tiles.second - tiles.first, 48U);
    handed = tiles.second;
  }

  first->SendZonesFilm(0, rest.at(0), 4.0F);
  second->SendZonesFilm(0, rest.at(1), 4.0F);
  EXPECT_TRUE(first->NextZone().IsEmpty());
  EXPECT_TRUE(second->NextZone().IsEmpty());
  EXPECT_EQ(first->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second->Next().kind, MessageKind::kEnd);
  const auto figures = run->Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 4U);
}

// The image tiles of the zones that a slow render node and a fast one get
// next, in a run of `image_tiles` image tiles of 4 passes, with T of 1 s.
struct SlowAndFast {
  // The image tiles of the slow render node's zone, and of the fast one's.
  std::uint32_t slow = 0;
  std::uint32_t fast = 0;
};

// Plays a run of `image_tiles` image tiles of 4 passes on two render nodes,
// and returns the sizes of their first zones by rate. Both start with 64 image
// tiles. After 1 s, the fast one sends all 4 passes of its zone, and the slow
// one sends 1 pass of its zone: the fast one is 4 times as fast. The slow one
// then asks first, with more left, and the fast one after it. The fast one
// takes the rest, and the run ends.
SlowAndFast ZonesOfASlowAndAFastRenderNode(std::uint32_t image_tiles) {
  const auto run = RowRun(4, image_tiles);
  if (run == nullptr) {
    return {};
  }
  const auto fast = RowNode(*run, image_tiles, "render-01");
  const auto slow = RowNode(*run, image_tiles, "render-02");
  EXPECT_EQ(TilesOf(fast->AskProduct(0)), (ImageTiles{0, 64}));
  EXPECT_EQ(TilesOf(slow->AskProduct(0)), (ImageTiles{64, 128}));
  run->clock().Advance(std::chrono::milliseconds(1000));
  fast->SendZonesFilm(0, TilePasses(0, 64, 0, 4), 4.0F);
  slow->SendZonesFilm(0, TilePasses(64, 128, 0, 1), 1.0F);

  const ImageTiles slow_zone = TilesOf(slow->AskProduct(0));
  const ImageTiles fast_zone = TilesOf(fast->AskProduct(0));
  EXPECT_EQ(slow_zone.first, 128U);
  EXPECT_EQ(fast_zone.first, slow_zone.second);

  contract::film::ZonePasses fast_rest =
      TilePasses(fast_zone.first, fast_zone.second, 0, 4);
  for (std::uint32_t handed = fast_zone.second; handed < image_tiles;) {
    const ImageTiles tiles = TilesOf(fast->AskProduct(0));
    if (tiles.first != handed || tiles.second <= handed) {
      ADD_FAILURE() << "a zone of image tiles " << tiles.first << " to "
                    << tiles.second << " after " << handed;
      return {};
    }
    fast_rest.Add(TilePasses(tiles.first, tiles.second, 0, 4));
    handed = tiles.second;
  }
  fast->SendZonesFilm(0, fast_rest, 4.0F);
  contract::film::ZonePasses slow_rest = TilePasses(64, 128, 1, 4);
  slow_rest.Add(TilePasses(slow_zone.first, slow_zone.second, 0, 4));
  slow->SendZonesFilm(0, slow_rest, 4.0F);
  EXPECT_TRUE(fast->NextZone().IsEmpty());
  EXPECT_TRUE(slow->NextZone().IsEmpty());
  EXPECT_EQ(fast->Next().kind, MessageKind::kEnd);
  EXPECT_EQ(slow->Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run->Result().has_value());
  return {.slow = slow_zone.second - slow_zone.first,
          .fast = fast_zone.second - fast_zone.first};
}

// The slower of two render nodes gets the smaller zone while much is left,
// where each zone is the work of T. The image is 1024 image tiles of 4 passes.
// The fast one renders a quarter of a pass of the image per second, which is
// 256 passes of image tiles in T, so 64 image tiles. The slow one renders a
// sixteenth of a pass per second, which is 64 passes of image tiles in T, so
// 16 image tiles. The shares of the 3584 passes of image tiles left are more
// than both.
TEST_F(ZonesTest, TheSlowerRenderNodeGetsTheSmallerZoneWithMuchLeft) {
  const SlowAndFast zones = ZonesOfASlowAndAFastRenderNode(1024);
  EXPECT_EQ(zones.slow, 16U);
  EXPECT_EQ(zones.fast, 64U);
}

// The slower of two render nodes gets the smaller zone when little is left,
// where each zone is a share by rate. The image is 256 image tiles of 4
// passes. The fast one renders a pass of the image per second, and the slow
// one a quarter of a pass: the work of T is 64 image tiles for the fast one,
// and 16 for the slow one. 512 passes of image tiles are left. The slow one's
// share is ⌈512 × 0.25 / (2 × 1.25)⌉ = 52 passes, so 13 image tiles. Of the
// 460 passes then left, the fast one's share is 460 × 1 / (2 × 1.25) = 184
// passes, so 46 image tiles. The slow one asked first, with more left, and
// still gets less.
TEST_F(ZonesTest, TheSlowerRenderNodeGetsTheSmallerZoneWithLittleLeft) {
  const SlowAndFast zones = ZonesOfASlowAndAFastRenderNode(256);
  EXPECT_EQ(zones.slow, 13U);
  EXPECT_EQ(zones.fast, 46U);
}

}  // namespace
}  // namespace umbra::coordinator::run
