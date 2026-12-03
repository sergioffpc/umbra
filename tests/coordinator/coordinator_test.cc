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
// image, so the figures of the fold are checked apart from the pixels.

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
#include <vector>

#include "stage_render.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/delegate/session.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/remote/liveness.h"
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

}  // namespace
}  // namespace umbra::coordinator
