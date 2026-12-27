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

#include "umbra/coordinator/image/display.h"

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
#include <vector>

#include "in_memory_transport.h"
#include "send_film.h"
#include "stage_render.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/run/coordinator_node.h"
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

// Asks on `connection` for blocks of frame 0 until they hold `passes` passes,
// of any product. The coordinator node accepts a partial film only when its
// render node holds the passes in it, so the test takes them first.
void TakePasses(network::transport::Connection& connection,
                std::uint32_t passes) {
  std::uint32_t taken = 0;
  while (taken < passes) {
    ASSERT_TRUE(
        network::protocol::Send(connection,
                                network::protocol::PassRequest{
                                    .frame = base::quantity::FrameIndex(0)})
            .has_value());
    const auto block = network::protocol::ReadBlock(
        Expect(connection, network::transport::MessageKind::kBlock));
    ASSERT_TRUE(block.has_value());
    ASSERT_FALSE(block->passes.IsEmpty());
    taken += block->passes.size().Value();
  }
}

// Sends a partial film of `product` once the coordinator node grants it. Each
// of the kPixels pixels holds the passes of `ranges`. Each of the `floats`
// floats of the var plane is `value`.
void SendFilm(network::transport::Connection& connection,
              network::protocol::ProductFrame product,
              const contract::film::PassRanges& ranges, std::uint64_t floats,
              float value) {
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = product})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  // One plane holds every float. The coordinator node reads the planes as one
  // stream, however the partial film cuts it.
  std::vector<float> counts(kPixels,
                            static_cast<float>(ranges.passes().Value()));
  std::vector<float> means(floats, value);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = means,
       .channels = base::quantity::ChannelCount(1)}};
  ASSERT_TRUE(network::protocol::SendFilm(connection, product, ranges,
                                          {.counts = counts, .vars = planes})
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
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  Expect(connection, network::transport::MessageKind::kFrame);
  ASSERT_TRUE(
      network::protocol::Send(connection,
                              network::protocol::CommittedFrame{
                                  .frame = base::quantity::FrameIndex(0),
                                  .devices = {{}},
                                  .views = {}})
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

}  // namespace
}  // namespace umbra::coordinator::run
