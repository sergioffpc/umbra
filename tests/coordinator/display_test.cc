// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what the coordinator of a distributed render shows
// (include/umbra/coordinator/coordinator.h): its own folded film, read
// between two folds, one product frame at a time, in the products' order:
// Begin as the product frame starts showing, an Update each time a film of
// it folds, End once it holds every pass. The render node is scripted by
// the test: it joins, commits the frame and sends films of constant means
// that the coordinator folds, asking nothing of the display itself.

#include "umbra/render/display.h"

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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/error.h"
#include "umbra/device/colorimetry.h"
#include "umbra/device/device.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/render_product.h"

namespace umbra::coordinator {
namespace {

using delegate::StageRender;

// Two products of 4 by 2 pixels: the beauty's color, 4 passes, and the
// aux's depth, 2 passes.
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

// The pixels of each product, and the floats of its var's plane: 4
// channels, and 1.
constexpr std::uint64_t kPixels = 4 * 2;
constexpr std::uint64_t kBeautyFloats = kPixels * 4;
constexpr std::uint64_t kAuxFloats = kPixels;

// A display that records each call, and the first value of the first var
// at each Update.
class RecordingDisplay final : public render::Display {
 public:
  void Begin(const render::RenderProduct& product,
             std::span<const render::RenderedVar> vars) override {
    calls.push_back("Begin " +
                    product.file.substr(product.file.rfind('/') + 1));
    vars_ = vars;
  }
  void Update(const device::PixelWindow& /*region*/) override {
    calls.emplace_back("Update");
    shown.push_back(vars_.empty() || vars_.front().pixels.empty()
                        ? -1.0F
                        : vars_.front().pixels.front());
  }
  void End() override {
    calls.emplace_back("End");
    vars_ = {};
  }

  std::vector<std::string> calls;
  std::vector<float> shown;

 private:
  std::span<const render::RenderedVar> vars_;
};

// The next message on `connection` within a few seconds, which must be of
// `kind`; its payload.
std::vector<std::byte> Expect(cluster::Connection& connection,
                              cluster::MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(10));
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << cluster::MessageKindName(kind);
      return {};
    }
    if (received->status == cluster::ReceiveStatus::kMessage &&
        received->kind == kind) {
      return {received->payload.begin(), received->payload.end()};
    }
  }
  ADD_FAILURE() << "no " << cluster::MessageKindName(kind);
  return {};
}

// Sends a film of `product`, of the passes of `ranges` in each of its
// kPixels pixels, every one of the `floats` floats of its var's plane
// `value`, once the coordinator lets it go.
void SendFilm(cluster::Connection& connection, remote::ProductFrame product,
              const device::PassRanges& ranges, std::uint64_t floats,
              float value) {
  ASSERT_TRUE(remote::Send(connection, remote::FilmReady{.product = product})
                  .has_value());
  Expect(connection, cluster::MessageKind::kFilmSend);
  // One plane of every float: the coordinator reads the planes as one
  // stream, however the film cuts it.
  std::vector<float> counts(kPixels, static_cast<float>(ranges.passes()));
  std::vector<float> means(floats, value);
  const std::vector<device::FilmVar> planes{
      {.source = device::VarSource::kColor, .pixels = means, .channels = 1}};
  ASSERT_TRUE(remote::SendFilm(connection, product, ranges,
                               {.counts = counts, .vars = planes})
                  .has_value());
}

class CoordinatorDisplayTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

TEST_F(CoordinatorDisplayTest, ShowsEachProductFramesFilmAsItsFilmsFold) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  RecordingDisplay display;
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network, {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = &display,
                                      .writing = {},
                                      .frame_ended = {},
                                  });
  });
  auto link = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  cluster::Connection& connection = *link->control;
  Expect(connection, cluster::MessageKind::kRun);
  ASSERT_TRUE(remote::Send(connection,
                           remote::NodeJoin{
                               .host = "scripted",
                               .devices = {{.name = "cpu0",
                                            .kind = device::DeviceKind::kCpu,
                                            .memory_bytes = 0}},
                               .identity = *(*local)->Identity(),
                               .load_time = {},
                           })
                  .has_value());
  Expect(connection, cluster::MessageKind::kAccepted);
  Expect(connection, cluster::MessageKind::kFrame);
  ASSERT_TRUE(remote::Send(connection,
                           remote::CommittedFrame{
                               .frame = 0, .devices = {{}}, .views = {}})
                  .has_value());

  // The beauty in two films, 1 then 3 everywhere: its mean goes from 1 to
  // 2.5. The aux, whose film folds while the beauty shows, in one.
  const remote::ProductFrame beauty{.frame = 0, .product = 0};
  const remote::ProductFrame aux{.frame = 0, .product = 1};
  SendFilm(connection, beauty, {{.first = 0, .end = 1}}, kBeautyFloats, 1.0F);
  SendFilm(connection, aux, {{.first = 0, .end = 2}}, kAuxFloats, 7.0F);
  SendFilm(connection, beauty, {{.first = 1, .end = 4}}, kBeautyFloats, 3.0F);
  Expect(connection, cluster::MessageKind::kEnd);
  // A render node that sends no figures and closes: the coordinator waits
  // for none.
  connection.Close();
  coordinating.join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_EQ(display.calls, (std::vector<std::string>{
                               "Begin beauty.exr", "Update", "Update", "End",
                               "Begin aux.exr", "Update", "End"}));
  // The beauty shows the red of the ACEScg of its XYZ, the aux its depth.
  const auto red = [](float mean) {
    return std::get<0>(device::ToAcescg({.xyz = {mean, mean, mean}}).rgb);
  };
  ASSERT_EQ(display.shown.size(), 3U);
  EXPECT_FLOAT_EQ(display.shown.at(0), red(1.0F));
  EXPECT_FLOAT_EQ(display.shown.at(1), red(2.5F));
  EXPECT_EQ(display.shown.at(2), 7.0F);
}

}  // namespace
}  // namespace umbra::coordinator
