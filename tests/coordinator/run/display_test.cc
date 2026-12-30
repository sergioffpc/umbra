// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests what a coordinator node shows on the display while it renders
// (include/umbra/coordinator/run/coordinator_node.h). The display is a window
// that shows the products as they fill in
// (include/umbra/coordinator/image/display.h).
//
// The coordinator node shows its own product film, and asks nothing of a render
// node for it. It shows one product frame at a time, in the products' order:
//
// 1. Begin, as the product frame's turn comes. When partial films have folded
//    before that, an Update shows them at once.
// 2. Update, each time a partial film of the product frame folds.
// 3. End, once the product film holds every pass.
//
// The test plays the render node, message by message. It joins, commits the
// frame, and sends partial films whose floats are all one value. So the test
// knows the mean that every update shows. A display that writes down each call
// stands for the window.
//
// A guided frame shows the small image of its learning phase first, enlarged,
// in the pixels that no partial film has reached yet
// (include/umbra/contract/pass/learning.h).

#include "umbra/coordinator/image/display.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fake_render_node.h"
#include "in_memory_transport.h"
#include "send_film.h"
#include "stage_render.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/network/protocol/chunks.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::coordinator::run {
namespace {

using render::frontend::session::StageRender;

// The product frame of product number `product` of frame `frame`.
network::protocol::ProductFrame ProductFrameOf(std::uint32_t frame,
                                               std::uint32_t product) {
  return {
      .frame = base::quantity::FrameIndex(frame),
      .product = base::quantity::ProductIndex(product),
  };
}

// The batch of the passes from `first` up to, and not including, `end`.
contract::film::PassBatch BatchOf(std::uint32_t first, std::uint32_t end) {
  return {
      .first = base::quantity::PassIndex(first),
      .end = base::quantity::PassIndex(end),
  };
}

// A stage of two render products of 4 × 2 pixels. The beauty holds color,
// in 4 passes. The aux holds depth, in 2 passes.
constexpr std::string_view kStage = R"(#usda 1.0
(
    defaultPrim = "World"
    renderSettingsPrimPath = "/Render/final"
)

def Xform "World"
{
    def Camera "camera"
    {
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </World/camera>
        int2 resolution = (4, 2)
        int umbra:samplesPerPixel = 4
        rel products = [</Render/beauty>, </Render/aux>]
    }

    def RenderProduct "beauty"
    {
        token productName = "beauty.exr"
        rel orderedVars = </Render/color>
    }

    def RenderProduct "aux"
    {
        token productName = "aux.exr"
        int umbra:samplesPerPixel = 2
        rel orderedVars = </Render/depth>
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
        uniform token dataType = "color4f"
    }
    def RenderVar "depth"
    {
        uniform string sourceName = "depth"
        uniform token dataType = "float"
    }
}
)";

// The pixels of each product, and the floats of each product's plane. The
// beauty has 4 channels per pixel, and the aux has 1.
constexpr std::uint64_t kPixels = 4 * 2;
constexpr std::uint64_t kBeautyFloats = kPixels * 4;
constexpr std::uint64_t kAuxFloats = kPixels;
// The zone of every product: its whole image, the one image tile that it fits
// in.
constexpr contract::product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// A display that records each call. At each Update, it also records the first
// float of the first render var, as the display shows it.
class RecordingDisplay final : public image::Display {
 public:
  void Begin(const contract::product::RenderProduct& product,
             std::span<const contract::product::RenderedVar> vars) override {
    calls.push_back("Begin " +
                    product.file.substr(product.file.rfind('/') + 1));
    vars_ = vars;
  }
  void Update(const contract::product::PixelWindow& /*region*/) override {
    calls.emplace_back("Update");
    shown.push_back(vars_.empty() || vars_.front().pixels.empty()
                        ? -1.0F
                        : vars_.front().pixels.front());
    pictures.emplace_back();
    if (!vars_.empty()) {
      pictures.back().assign(vars_.front().pixels.begin(),
                             vars_.front().pixels.end());
    }
  }
  void End() override {
    calls.emplace_back("End");
    vars_ = {};
  }

  // The calls so far, in order. A Begin names its product's file.
  std::vector<std::string> calls;
  // The first float shown at each Update, in order. −1 stands for a product
  // with no pixels to show.
  std::vector<float> shown;
  // Every float of the first render var shown at each Update, in order.
  std::vector<std::vector<float>> pictures;

 private:
  // The render vars of the product shown, as Begin gave them. Empty between End
  // and the next Begin.
  std::span<const contract::product::RenderedVar> vars_;
};

// Returns the payload of the next message of `kind` on `connection`. It
// waits up to 10 s, and fails the test if the message does not come.
std::vector<std::byte> Expect(network::transport::Connection& connection,
                              network::transport::MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(10));
    if (!received.has_value() ||
        received->status == network::transport::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << network::transport::MessageKindName(kind);
      return {};
    }
    if (received->status == network::transport::ReceiveStatus::kMessage &&
        received->kind == kind) {
      return {received->payload.begin(), received->payload.end()};
    }
  }
  ADD_FAILURE() << "no " << network::transport::MessageKindName(kind);
  return {};
}

// Asks on `connection` for zones of frame 0 until they hold `passes` passes,
// of any product. The coordinator node accepts a partial film only when its
// render node holds the passes in it, so the test takes them first.
void TakePasses(network::transport::Connection& connection,
                std::uint32_t passes) {
  std::uint32_t held = 0;
  while (held < passes) {
    ASSERT_TRUE(
        network::protocol::Send(connection,
                                network::protocol::ZoneRequest{
                                    .frame = base::quantity::FrameIndex(0)})
            .has_value());
    const auto taken = network::protocol::ReadHandedZone(
        Expect(connection, network::transport::MessageKind::kZone));
    ASSERT_TRUE(taken.has_value());
    ASSERT_FALSE(taken->passes.IsEmpty());
    held += taken->passes.size().Value();
  }
}

// The image tiles of a product of `width` × `height` pixels, whose data
// window is its whole image.
contract::film::FilmImageTiles ImageTilesOf(std::int32_t width,
                                            std::int32_t height) {
  return {{.first = {0, 0}, .end = {width, height}},
          contract::product::ImageTileOrder::kHilbert};
}

// Sends a partial film of `product` once the coordinator node grants it. Each
// of the kPixels pixels holds the passes of `passes`. Each of the `floats`
// floats of the var plane is `value`.
void SendFilm(network::transport::Connection& connection,
              network::protocol::ProductFrame product,
              contract::film::PassBatch passes, std::uint64_t floats,
              float value) {
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = product})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  // One plane holds every float. The coordinator node reads the planes as one
  // stream, however the partial film cuts it.
  std::vector<float> counts(kPixels, static_cast<float>(passes.size().Value()));
  std::vector<float> means(floats, value);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = means,
       .channels = base::quantity::ChannelCount(
           static_cast<std::uint32_t>(floats / kPixels))}};
  ASSERT_TRUE(network::protocol::SendFilm(
                  connection, product,
                  contract::film::ZonePasses(kZone, passes.size()),
                  ImageTilesOf(4, 2), {.counts = counts, .vars = planes})
                  .has_value());
}

// The tests of the display. The suite initializes StageRender once, before its
// first test.
class CoordinatorNodeDisplayTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// The display shows a product film each time a partial film folds into it, one
// product at a time. The beauty gets two partial films, and the aux gets one
// between them. The display shows both of the beauty's first. The aux waits for
// its turn, and then shows the partial film already folded.
TEST_F(CoordinatorNodeDisplayTest, ShowsEachProductFramesFilmAsItsFilmsFold) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  RecordingDisplay display;
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network, {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = &display,
                                      .writing = {},
                                      .frame_ended = {},
                                  });
  });
  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("scripted"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = contract::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::nullopt,
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  Expect(connection, network::transport::MessageKind::kFrame);
  ASSERT_TRUE(
      network::protocol::Send(connection,
                              network::protocol::CommittedFrame{
                                  .frame = base::quantity::FrameIndex(0),
                                  .devices = {{}},
                                  .views = {},
                                  .host_copies = {}})
          .has_value());

  // The render node takes the beauty's 4 passes and the aux's 2. The beauty
  // arrives in two partial films: 1 pass of value 1, then 3 passes of value 3.
  // Its mean goes from 1 to (1 + 3 × 3)/4 = 2.5. The aux arrives in one partial
  // film, which folds while the beauty shows.
  const network::protocol::ProductFrame beauty = ProductFrameOf(0, 0);
  const network::protocol::ProductFrame aux = ProductFrameOf(0, 1);
  TakePasses(connection, 6);
  SendFilm(connection, beauty, {BatchOf(0, 1)}, kBeautyFloats, 1.0F);
  SendFilm(connection, aux, {BatchOf(0, 2)}, kAuxFloats, 7.0F);
  SendFilm(connection, beauty, {BatchOf(1, 4)}, kBeautyFloats, 3.0F);
  Expect(connection, network::transport::MessageKind::kEnd);
  // The render node sends no figures and closes. The coordinator node waits for
  // none.
  connection.Close();
  coordinating.join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_EQ(display.calls, (std::vector<std::string>{
                               "Begin beauty.exr", "Update", "Update", "End",
                               "Begin aux.exr", "Update", "End"}));
  // The product film holds the beauty's color as XYZ, and the display shows it
  // as ACEScg (include/umbra/base/colorimetry/colorimetry.h). So its first
  // float is the red of that color. The aux shows its depth as it is.
  const auto red = [](float mean) {
    return std::get<0>(
        base::colorimetry::ToAcescg({.xyz = {mean, mean, mean}}).rgb);
  };
  ASSERT_EQ(display.shown.size(), 3U);
  EXPECT_FLOAT_EQ(display.shown.at(0), red(1.0F));
  EXPECT_FLOAT_EQ(display.shown.at(1), red(2.5F));
  EXPECT_EQ(display.shown.at(2), 7.0F);
}

// kStage at 8 × 4 pixels, with path guiding turned on. The small image of the
// learning phase is 2 × 1 pixels: each of its pixels stands for 4 × 4 pixels
// of the image.
std::string WideStage() {
  std::string stage(kStage);
  const std::string_view resolution = "int2 resolution = (4, 2)";
  stage.replace(stage.find(resolution), resolution.size(),
                "int2 resolution = (8, 4)");
  return scripted::WithPathGuiding(std::move(stage));
}

// The pixels of each product of WideStage.
constexpr std::size_t kWidePixels = 8 * 4;

// Sends a partial film of `product` of WideStage once the coordinator node
// grants it. Pixel i holds `counts[i]` samples, and each of its `channels`
// floats is `value`.
void SendWideFilm(network::transport::Connection& connection,
                  network::protocol::ProductFrame product,
                  contract::film::PassBatch passes, std::vector<float> counts,
                  std::uint32_t channels, float value) {
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = product})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  std::vector<float> means(counts.size() * channels, value);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = means,
       .channels = base::quantity::ChannelCount(channels)}};
  ASSERT_TRUE(network::protocol::SendFilm(
                  connection, product,
                  contract::film::ZonePasses(kZone, passes.size()),
                  ImageTilesOf(8, 4), {.counts = counts, .vars = planes})
                  .has_value());
}

// A guided frame shows the small image of its learning phase, enlarged, as
// soon as it comes, before any pass goes out. Each partial film then replaces
// it in the pixels that it reaches, and nothing of it is left once every
// pixel has its samples:
//
// 1. The own render node is asked for the small images, since the run has a
//    display. It sends the small image of the beauty's camera: X, Y and Z of
//    5 in its left pixel, and of 6 in its right one.
// 2. Its samples carry no light, so the frame renders unguided.
// 3. A first partial film reaches the left half alone, with 1 pass of 1. A
//    second one reaches every pixel, with 3 passes of 3.
TEST_F(CoordinatorNodeDisplayTest, AGuidedFrameShowsItsSmallImageFirst) {
  auto local = StageRender::Open(WideStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  RecordingDisplay display;
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network, {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = &display,
                                      .writing = {},
                                      .frame_ended = {},
                                      .own = OwnRenderNode::kForked,
                                  });
  });
  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("scripted"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = contract::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::nullopt,
                      .origin = network::protocol::NodeOrigin::kForked,
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  Expect(connection, network::transport::MessageKind::kFrame);
  ASSERT_TRUE(
      network::protocol::Send(connection,
                              network::protocol::CommittedFrame{
                                  .frame = base::quantity::FrameIndex(0),
                                  .devices = {{}},
                                  .views = {},
                                  .host_copies = {}})
          .has_value());

  const auto round = network::protocol::ReadLearn(
      Expect(connection, network::transport::MessageKind::kLearn));
  ASSERT_TRUE(round.has_value());
  EXPECT_EQ(round->images, contract::pass::ImageUse::kDisplay);
  EXPECT_EQ(round->products, std::vector{base::quantity::ProductIndex(0)});
  for (const network::protocol::SmallImageChunk& chunk :
       network::protocol::ChunksOf(network::protocol::SmallImageMessage{
           .frame = base::quantity::FrameIndex(0),
           .round = contract::pass::RoundIndex(0),
           .product = base::quantity::ProductIndex(0),
           .pixels = {5.0F, 5.0F, 5.0F, 1.0F, 6.0F, 6.0F, 6.0F, 1.0F},
       })) {
    ASSERT_TRUE(network::protocol::Send(connection, chunk).has_value());
  }
  ASSERT_TRUE(
      network::protocol::Send(connection,
                              network::protocol::SampleChunk{
                                  .frame = base::quantity::FrameIndex(0),
                                  .round = contract::pass::RoundIndex(0),
                                  .traced = base::quantity::PassCount(4),
                                  .part = network::protocol::ChunkPart::kLast,
                                  .samples = {}})
          .has_value());
  const auto field = network::protocol::ReadField(
      Expect(connection, network::transport::MessageKind::kField));
  ASSERT_TRUE(field.has_value());
  EXPECT_TRUE(field->bytes.empty());

  TakePasses(connection, 6);
  std::vector<float> left(kWidePixels, 0.0F);
  for (std::size_t pixel = 0; pixel < kWidePixels; ++pixel) {
    left.at(pixel) = pixel % 8 < 4 ? 1.0F : 0.0F;
  }
  SendWideFilm(connection, ProductFrameOf(0, 0), {BatchOf(0, 1)}, left, 4,
               1.0F);
  SendWideFilm(connection, ProductFrameOf(0, 1), {BatchOf(0, 2)},
               std::vector<float>(kWidePixels, 2.0F), 1, 7.0F);
  SendWideFilm(connection, ProductFrameOf(0, 0), {BatchOf(1, 4)},
               std::vector<float>(kWidePixels, 3.0F), 4, 3.0F);
  Expect(connection, network::transport::MessageKind::kEnd);
  connection.Close();
  coordinating.join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_EQ(display.calls, (std::vector<std::string>{
                               "Begin beauty.exr", "Update", "Update", "Update",
                               "End", "Begin aux.exr", "Update", "End"}));
  const auto red = [](float mean) {
    return std::get<0>(
        base::colorimetry::ToAcescg({.xyz = {mean, mean, mean}}).rgb);
  };
  // The red of each pixel of the beauty, row by row, at each of its Updates.
  const auto reds = [&display](std::size_t update) {
    std::vector<float> picked;
    const std::vector<float>& picture = display.pictures.at(update);
    for (std::size_t pixel = 0; pixel < picture.size() / 4; ++pixel) {
      picked.push_back(picture.at(pixel * 4));
    }
    return picked;
  };
  // Each row: the left pixel of the small image over columns 0 to 3, the
  // right one over columns 4 to 7.
  const auto rows = [](float left_red, float right_red) {
    std::vector<float> expected;
    for (std::size_t pixel = 0; pixel < kWidePixels; ++pixel) {
      expected.push_back(pixel % 8 < 4 ? left_red : right_red);
    }
    return expected;
  };
  ASSERT_EQ(display.pictures.size(), 4U);
  EXPECT_THAT(reds(0), testing::Pointwise(testing::FloatEq(),
                                          rows(red(5.0F), red(6.0F))));
  EXPECT_THAT(reds(1), testing::Pointwise(testing::FloatEq(),
                                          rows(red(1.0F), red(6.0F))));
  // The left half holds (1 + 3 × 3)/4 = 2.5, and the right half 3.
  EXPECT_THAT(reds(2), testing::Pointwise(testing::FloatEq(),
                                          rows(red(2.5F), red(3.0F))));
}

}  // namespace
}  // namespace umbra::coordinator::run
