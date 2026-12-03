// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a distributed render's two sides against each other, in one
// process: a coordinator (include/umbra/coordinator/coordinator.h), which
// reads the render settings, hands out the passes and folds the films, and
// one render node (include/umbra/remote/render_node.h), which opens the same
// stage through the render delegate, renders the passes it is handed on its
// device and sends back its films, over an InMemoryNetwork, with the clock
// the test steps.
//
// A pass computes the same whichever device renders it, and a film is a
// running mean weighted by its passes, so the images the coordinator writes
// must be those a local render of the same stage gives, up to the rounding
// of the merge, and every pass of every product must be folded once and
// only once: a pass folded twice, or lost, would still give a plausible
// image, so the figures of the fold are checked apart from the pixels. The
// test's clock moves a second at each read, past T between two batches, so
// the render node sends partial films as it renders, by swap and zero, and
// the image is a fold of those films.
//
// A render node scripted by the test, which renders nothing, shows how the
// coordinator lets films go: one film of a product frame at a time, the
// next only once the one before has folded.

#include "umbra/coordinator/coordinator.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "stage_render.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/delegate/session.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/render/channels.h"
#include "umbra/render/render_product.h"

namespace umbra::coordinator {
namespace {

using delegate::StageRender;

// A stage of two products, each of its own samples per pixel: the beauty's
// color, and the depth and normal of another, all of float channels, so that
// the files hold the floats rendered. A perspective camera sees a sphere
// lit by a distant light: each pixel's samples differ, at its edges above
// all, so that every pass counts.
constexpr std::string_view kStage = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/final"
)

def Xform "World"
{
    def Camera "camera"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 24
        float2 clippingRange = (0.1, 1000)
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Sphere "ball"
    {
        double radius = 1
        color3f[] primvars:displayColor = [(0.8, 0.5, 0.2)]
    }

    def DistantLight "sun"
    {
        float inputs:intensity = 3
        float3 xformOp:rotateXYZ = (-30, 20, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }
}

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </World/camera>
        int2 resolution = (24, 16)
        int umbra:samplesPerPixel = 6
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
        int umbra:samplesPerPixel = 3
        rel orderedVars = [</Render/depth>, </Render/normal>]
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
    def RenderVar "normal"
    {
        uniform string sourceName = "normal"
        uniform token dataType = "normal3f"
    }
}
)";

// A clock the test moves by hand: each read moves it on by one second, so
// that what the render node times between two reads takes one second.
class SteppedClock {
 public:
  // It, as a Clock; reads it, which outlives the Clock.
  [[nodiscard]] remote::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::seconds(steps_.fetch_add(1)));
    };
  }

 private:
  // The reads so far: the seconds since its epoch.
  std::atomic<std::int64_t> steps_{0};
};

// The stage the render node opens through the render delegate, on its one
// device, its products' passes from the coordinator.
class SessionStage final : public remote::NodeStage {
 public:
  explicit SessionStage(std::unique_ptr<delegate::Session> session)
      : session_(std::move(session)) {}

  std::expected<void, core::Error> StartFrame(
      std::optional<double> time_code) override {
    if (auto started = session_->StartFrame(time_code); !started) {
      return started;
    }
    return session_->AwaitCommitted();
  }

  std::expected<void, core::Error> FinishFrame() override {
    const auto finished = session_->FinishFrame();
    if (!finished.has_value()) {
      return std::unexpected(finished.error());
    }
    session_->EndFrame();
    return {};
  }

 private:
  std::unique_ptr<delegate::Session> session_;
};

// A render node of one CPU device, cpu0, which runs a run of the
// coordinator of `network` on a thread of its own until it ends, writing
// its own product files, if any, in `directory`.
class TestRenderNode {
 public:
  TestRenderNode(cluster::InMemoryNetwork& network,
                 std::filesystem::path directory, remote::Clock clock)
      : directory_(std::move(directory)),
        thread_([this, &network, clock = std::move(clock)] {
          auto link = network.Connect(cluster::Endpoint{});
          if (!link.has_value()) {
            ADD_FAILURE() << link.error().message();
            return;
          }
          const remote::RenderNode node{
              .host = "render-01",
              .devices = {{.name = "cpu0",
                           .kind = device::DeviceKind::kCpu,
                           .memory_bytes = 0}},
          };
          end_ = remote::ServeRun(
              *link, node,
              [this](std::string_view scene, std::string_view settings,
                     device::ProductPasses& passes)
                  -> std::expected<std::unique_ptr<remote::NodeStage>,
                                   core::Error> {
                auto session =
                    delegate::OpenSession(scene,
                                          {.settings = std::string(settings),
                                           .directory = directory_.string(),
                                           .passes = &passes},
                                          devices_, {});
                if (!session.has_value()) {
                  return std::unexpected(session.error());
                }
                return std::make_unique<SessionStage>(std::move(*session));
              },
              clock);
        }) {}

  // Waits for the run to end, and gives how it ended.
  [[nodiscard]] remote::RunEnd Join() {
    thread_.join();
    return end_;
  }

 private:
  std::filesystem::path directory_;
  device::cpu::CpuDevice device_{0};
  std::vector<device::Device*> devices_{&device_};
  remote::RunEnd end_ = remote::RunEnd::kCoordinatorLost;
  std::thread thread_;
};

// The floats of the var named `var`, of `channels` channels of `source`,
// in the part `part` read back from a product's file, a pixel's channels
// together, in the order a render buffer holds them.
std::vector<float> VarOf(const ext::oiio::ExrReadPart& part,
                         std::string_view var, render::RenderVarSource source,
                         std::uint32_t channels) {
  std::vector<std::size_t> columns;
  for (const std::string_view name : render::ChannelNames(source, channels)) {
    const std::string wanted = std::string(var) + "." + std::string(name);
    const auto found = std::ranges::find(part.channels, wanted);
    EXPECT_NE(found, part.channels.end()) << wanted;
    columns.push_back(static_cast<std::size_t>(found - part.channels.begin()));
  }
  const std::size_t width = part.channels.size();
  const std::size_t pixels = part.pixels.size() / width;
  std::vector<float> values;
  values.reserve(pixels * channels);
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
    for (const std::size_t column : columns) {
      values.push_back(part.pixels.at((pixel * width) + column));
    }
  }
  return values;
}

// Expects `written` to be `local` up to the rounding of a merge of running
// means, and `local` to be an image, not one value everywhere, which any
// render would match.
void ExpectSameImage(std::span<const float> written,
                     std::span<const float> local, std::string_view what) {
  ASSERT_EQ(written.size(), local.size()) << what;
  ASSERT_FALSE(local.empty()) << what;
  const auto [least, most] = std::ranges::minmax(local);
  EXPECT_GT(most - least, 0.1F) << what << " is flat";
  for (std::size_t index = 0; index < local.size(); ++index) {
    const float tolerance = 1e-5F * std::max(1.0F, std::abs(local[index]));
    ASSERT_NEAR(written[index], local[index], tolerance)
        << what << " at " << index;
  }
}

class CoordinatorTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

TEST_F(CoordinatorTest, OneRenderNodeRendersTheImagesOfALocalRender) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  ASSERT_TRUE((*local)->RenderFrame().has_value());
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network, {
                              .scene = (*local)->scene().string(),
                              .settings = {},
                              .directory = out.string(),
                              .frames = {std::nullopt},
                          });
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const auto beauty =
      ext::oiio::ReadMultipartExr((out / "beauty.exr").string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(
      VarOf(beauty->at(0), "color", render::RenderVarSource::kColor, 4),
      (*local)->Pixels("color", 0), "color");
  const auto aux = ext::oiio::ReadMultipartExr((out / "aux.exr").string());
  ASSERT_TRUE(aux.has_value()) << aux.error().message();
  ExpectSameImage(
      VarOf(aux->at(0), "depth", render::RenderVarSource::kDepth, 1),
      (*local)->Pixels("depth", 1), "depth");
  ExpectSameImage(
      VarOf(aux->at(0), "normal", render::RenderVarSource::kNormal, 3),
      (*local)->Pixels("normal", 1), "normal");
}

TEST_F(CoordinatorTest, FoldsEveryPassOfEveryProductFrameOnce) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network, {
                              .scene = (*local)->scene().string(),
                              .settings = {},
                              .directory = out.string(),
                              .frames = {std::nullopt, 1.0},
                          });
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->products.size(), 4U);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded, samples) << product.file;
    EXPECT_EQ(product.folded,
              device::PassRanges({{.first = 0, .end = samples}}))
        << product.file;
  }
}

TEST_F(CoordinatorTest, KnowsTheRenderNodeThatJoinedAndItsLoad) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network, {
                              .scene = (*local)->scene().string(),
                              .settings = {},
                              .directory = out.string(),
                              .frames = {std::nullopt},
                          });
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->render_nodes.size(), 1U);
  const RenderNodeFigures& joined = figures->render_nodes.front();
  EXPECT_EQ(joined.number, 1U);
  EXPECT_EQ(joined.host, "render-01");
  ASSERT_EQ(joined.devices.size(), 1U);
  EXPECT_EQ(joined.devices.front().name, "cpu0");
  // One step of the clock between the two reads that time the load.
  EXPECT_EQ(joined.load_time, std::chrono::seconds(1));
}

TEST_F(CoordinatorTest, ReservesTwoFilmsOfEachProductsLargestFrame) {
  // The resolution grows from frame 1 to frame 2: 24 by 16, then 32 by 20.
  std::string stage(kStage);
  const std::string resolution = "int2 resolution = (24, 16)";
  stage.replace(stage.find(resolution), resolution.size(),
                "int2 resolution.timeSamples = {1: (24, 16), 2: (32, 20)}");
  auto local = StageRender::Open(stage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network, {
                              .scene = (*local)->scene().string(),
                              .settings = {},
                              .directory = out.string(),
                              .frames = {1.0, 2.0},
                          });
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // Two films of 32 × 20 pixels of float32: the beauty's 4 channels of
  // color, the aux's 1 of depth and 3 of normal.
  constexpr std::uint64_t kLargest = 32 * 20 * 4 * sizeof(float);
  EXPECT_EQ(figures->film_bytes,
            (std::vector<std::uint64_t>{2 * kLargest, 2 * kLargest}));
}

// The next message on `connection` within a few seconds, which must be of
// `kind`; its payload.
std::vector<std::byte> Expect(cluster::Connection& connection,
                              cluster::MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << cluster::MessageKindName(kind);
      return {};
    }
    if (received->status == cluster::ReceiveStatus::kMessage) {
      EXPECT_EQ(received->kind, kind)
          << cluster::MessageKindName(received->kind);
      return {received->payload.begin(), received->payload.end()};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ADD_FAILURE() << "no " << cluster::MessageKindName(kind);
  return {};
}

// Whether `connection` receives no message for a while.
bool StaysQuiet(cluster::Connection& connection) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() ||
        received->status != cluster::ReceiveStatus::kTimedOut) {
      ADD_FAILURE() << (received.has_value() &&
                                received->status ==
                                    cluster::ReceiveStatus::kMessage
                            ? cluster::MessageKindName(received->kind)
                            : "closed");
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// Sends `floats` floats of 0.5 on `connection` as kFilmChunk messages of
// product frame `product`, `chunks` of them.
void SendChunks(cluster::Connection& connection, remote::ProductFrame product,
                std::size_t floats, std::size_t chunks) {
  const std::vector<float> means(floats, 0.5F);
  const std::span<const float> all(means);
  const std::size_t each = (floats + chunks - 1) / chunks;
  for (std::size_t first = 0; first < floats; first += each) {
    const auto part = all.subspan(first, std::min(each, floats - first));
    std::vector<std::span<const std::byte>> parts{
        std::as_bytes(std::span(&product.frame, 1)),
        std::as_bytes(std::span(&product.product, 1)),
        std::as_bytes(part),
    };
    ASSERT_TRUE(connection.SendParts(cluster::MessageKind::kFilmChunk, parts)
                    .has_value());
  }
}

// Sends the header of a film of `product` of the passes of `ranges` and
// `floats` floats on `connection`.
void SendHead(cluster::Connection& connection, remote::ProductFrame product,
              const device::PassRanges& ranges, std::uint64_t floats) {
  std::vector<std::uint32_t> words{product.frame, product.product};
  const auto count = static_cast<std::uint64_t>(ranges.ranges().size());
  std::vector<std::uint32_t> bounds;
  for (const device::PassBatch& range : ranges.ranges()) {
    bounds.push_back(range.first);
    bounds.push_back(range.end);
  }
  std::vector<std::span<const std::byte>> parts{
      std::as_bytes(std::span(words)),
      std::as_bytes(std::span(&count, 1)),
      std::as_bytes(std::span(bounds)),
      std::as_bytes(std::span(&floats, 1)),
  };
  ASSERT_TRUE(connection.SendParts(cluster::MessageKind::kFilmHeader, parts)
                  .has_value());
}

TEST_F(CoordinatorTest, LetsASecondFilmOfAProductFrameGoOnlyOnceTheFirstFolds) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network, {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .frames = {std::nullopt},
                                  });
  });
  auto link = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  cluster::Connection& connection = *link->control;

  // Joins with one device, commits the frame, and takes every pass: six of
  // the beauty, three of the aux, a block of one at a time.
  Expect(connection, cluster::MessageKind::kRun);
  ASSERT_TRUE(remote::Send(connection,
                           remote::NodeJoin{
                               .host = "scripted",
                               .devices = {{.name = "cpu0",
                                            .kind = device::DeviceKind::kCpu,
                                            .memory_bytes = 0}},
                               .load_time = {},
                           })
                  .has_value());
  Expect(connection, cluster::MessageKind::kAccepted);
  Expect(connection, cluster::MessageKind::kFrame);
  ASSERT_TRUE(
      remote::Send(connection, remote::CommittedFrame{.frame = 0}).has_value());
  for (int request = 0; request < 9; ++request) {
    ASSERT_TRUE(
        remote::Send(connection, remote::PassRequest{.frame = 0}).has_value());
    auto block =
        remote::ReadBlock(Expect(connection, cluster::MessageKind::kBlock));
    ASSERT_TRUE(block.has_value());
    if (block->passes.IsEmpty()) {
      block =
          remote::ReadBlock(Expect(connection, cluster::MessageKind::kBlock));
      ASSERT_TRUE(block.has_value());
    }
    ASSERT_FALSE(block->passes.IsEmpty());
  }
  // The empty block after the aux's last pass.
  Expect(connection, cluster::MessageKind::kBlock);

  // The beauty's first film, half sent, then a second film of it ready: it
  // waits until the first has folded.
  constexpr std::uint64_t kFloats = 24 * 16 * 4;
  const remote::ProductFrame beauty{.frame = 0, .product = 0};
  ASSERT_TRUE(remote::Send(connection, remote::FilmReady{.product = beauty})
                  .has_value());
  Expect(connection, cluster::MessageKind::kFilmSend);
  SendHead(connection, beauty, {{.first = 0, .end = 3}}, kFloats);
  SendChunks(connection, beauty, kFloats / 2, 1);
  ASSERT_TRUE(remote::Send(connection, remote::FilmReady{.product = beauty})
                  .has_value());
  EXPECT_TRUE(StaysQuiet(connection));
  SendChunks(connection, beauty, kFloats / 2, 2);
  const auto granted = remote::ReadFilmGrant(
      Expect(connection, cluster::MessageKind::kFilmSend));
  ASSERT_TRUE(granted.has_value());
  EXPECT_EQ(granted->product, beauty);
  SendHead(connection, beauty, {{.first = 3, .end = 6}}, kFloats);
  SendChunks(connection, beauty, kFloats, 3);

  const remote::ProductFrame aux{.frame = 0, .product = 1};
  ASSERT_TRUE(
      remote::Send(connection, remote::FilmReady{.product = aux}).has_value());
  Expect(connection, cluster::MessageKind::kFilmSend);
  SendHead(connection, aux, {{.first = 0, .end = 3}}, kFloats);
  SendChunks(connection, aux, kFloats, 1);
  Expect(connection, cluster::MessageKind::kEnd);
  coordinating.join();

  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 2U);
  EXPECT_EQ(figures->products.at(0).films, 2U);
  EXPECT_EQ(figures->products.at(0).folded,
            device::PassRanges({{.first = 0, .end = 6}}));
  EXPECT_EQ(figures->products.at(1).films, 1U);
}

}  // namespace
}  // namespace umbra::coordinator
