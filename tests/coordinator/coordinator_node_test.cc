// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a distributed render, with both of its sides in one process. The
// two sides talk over an InMemoryNetwork:
// - A coordinator node (include/umbra/coordinator/coordinator_node.h) reads the
//   render settings, hands out the sample passes and folds the partial films.
// - A render node (include/umbra/remote/render_node.h) opens the same stage
//   through the render delegate. It renders the passes it is handed on its
//   device, and sends back its partial films.
//
// The results do not depend on how fast each side runs. The test steps the
// render node's clock by hand. The coordinator node's clock stands still, so
// the coordinator node loses no render node for being slow on a loaded machine.
// Render nodes that must all take part meet before any of them renders a pass.
//
// A pass gives the same samples on any device. A film is a running mean,
// weighted by its counts. So the images the coordinator node writes equal those
// of a local render of the same stage, up to the rounding of the merge.
// Every pass of every product is also folded exactly once. A pass folded
// twice, or lost, still gives a plausible image. So the tests check the
// figures of the fold apart from the pixels.
//
// The render node's clock moves one second at each read. Between two batches
// it passes the film interval T. So the render node sends partial films while
// it renders, by swap and zero, and the image is a fold of those films.
//
// A render node that the test scripts renders nothing. It shows how the
// coordinator node grants films: one film of a product frame at a time. The
// coordinator node grants the next film only once the one before has folded.

#include "umbra/coordinator/coordinator_node.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "diagnostics_capture.h"
#include "fake_render_node.h"
#include "in_memory_transport.h"
#include "layer_registry.h"
#include "stage_render.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/frame_report.h"
#include "umbra/core/error.h"
#include "umbra/delegate/session.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/change_set.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/ext/oiio/oiio.h"
#include "umbra/ext/usd/scene.h"
#include "umbra/math/projection.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/channels.h"
#include "umbra/render/checkpoint.h"
#include "umbra/render/film_color.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"
#include "umbra/resume/resume.h"

namespace umbra::coordinator {
namespace {

using delegate::StageRender;

// A stage of two render products, each with its own samples per pixel. The
// beauty holds the color, and the aux holds the depth and the normal. Every
// channel is a float, so the files hold the floats as rendered. A
// perspective camera sees a sphere lit by a distant light. The samples of a
// pixel differ, above all at the sphere's edges, so every pass counts.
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

// A clock the test moves by hand. Each read moves the clock one second on.
// So whatever the render node times between two reads takes one second.
class SteppedClock {
 public:
  // This clock as a remote::Clock. The SteppedClock outlives the Clock.
  [[nodiscard]] remote::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::seconds(steps_.fetch_add(1)));
    };
  }

 private:
  // The reads so far, which are the seconds since the clock's epoch.
  std::atomic<std::int64_t> steps_{0};
};

// The coordinator node's clock in these tests, which stands still. The
// coordinator node times three things on its clock:
// - a render node's silence, up to kSilence;
// - a send that stalls, up to kSilence;
// - its wait for the figures of the last frame.
// On the steady clock, a loaded machine or a sanitizer's slowdown could make
// the coordinator node lose a render node that is only slow. With a clock that
// stands still, the coordinator node loses no render node for time. It measures
// no rate, so each block is one pass per device, and it sends no heartbeat.
// tests/coordinator/losses_test.cc steps a clock of its own through those
// rules.
remote::Clock StillClock() {
  return [] { return std::chrono::steady_clock::time_point{}; };
}

// The place where the render nodes of a test meet before any of them
// renders a pass. Each render node that arrives waits until all `count`
// have arrived. So every render node joins the run before the first one can
// render every pass and end the run, however late the others load the
// stage.
class Rendezvous {
 public:
  explicit Rendezvous(int count) : waiting_(count) {}

  // Waits until every render node has arrived. Fails the test after a
  // minute, which guards against a render node that never comes.
  void Arrive() {
    std::unique_lock lock(mutex_);
    if (--waiting_ == 0) {
      all_.notify_all();
      return;
    }
    if (!all_.wait_for(lock, std::chrono::minutes(1),
                       [this] { return waiting_ <= 0; })) {
      ADD_FAILURE() << waiting_ << " render node(s) never came";
    }
  }

 private:
  std::mutex mutex_;
  std::condition_variable all_;
  // The render nodes yet to arrive.
  int waiting_;
};

// Serializes the OpenUSD work of a test's render nodes: opening the stage,
// syncing a frame and closing the stage. Outside the tests, a render node
// runs alone in its process. Two render nodes in one process would sync at
// once. OpenUSD guards its registries and statics inside its uninstrumented
// libraries. ThreadSanitizer does not see those guards, so it reports races
// that the guards prevent. The devices still commit and render side by side.
std::mutex& OpenUsdWork() {
  static std::mutex work;
  return work;
}

// The stage a render node opens through the render delegate, on the render
// node's devices. The coordinator node hands out the passes of its products.
// The devices see no frame until the render node commits it.
class SessionStage final : public remote::NodeStage {
 public:
  // The stage of `session`. Its first commit waits at `meeting`, unless
  // `meeting` is null.
  SessionStage(std::unique_ptr<delegate::Session> session, Rendezvous* meeting)
      : session_(std::move(session)), meeting_(meeting) {}
  SessionStage(const SessionStage&) = delete;
  SessionStage& operator=(const SessionStage&) = delete;
  SessionStage(SessionStage&&) = delete;
  SessionStage& operator=(SessionStage&&) = delete;
  // Closes the session under the lock of OpenUsdWork().
  ~SessionStage() override {
    const std::scoped_lock lock(OpenUsdWork());
    session_.reset();
  }

  std::expected<render::StageIdentity, core::Error> Identity() const override {
    return session_->Layers().and_then(
        [](const std::vector<render::LayerSource>& layers) {
          return render::IdentityOf(layers);
        });
  }

  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t number, std::optional<double> time_code) override {
    const std::scoped_lock lock(OpenUsdWork());
    if (auto started = session_->StartFrame(number, time_code); !started) {
      return std::unexpected(started.error());
    }
    std::vector<std::string> paths;
    for (const render::RenderProduct& product : session_->synced().products) {
      paths.push_back(product.path);
    }
    return paths;
  }

  std::vector<remote::ProductView> Views() const override {
    std::vector<remote::ProductView> views;
    for (const render::RenderProduct& product : session_->synced().products) {
      views.push_back({
          .world_to_camera = product.world_to_camera,
          .world_to_ndc = product.world_to_ndc,
          .file_pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      });
    }
    return views;
  }

  std::expected<std::vector<remote::DeviceCommit>, core::Error> CommitFrame()
      override {
    // The render node commits a frame once the coordinator node announces it.
    // That is after the render node joins, and before it asks for a pass.
    if (meeting_ != nullptr) {
      std::exchange(meeting_, nullptr)->Arrive();
    }
    const auto committed = session_->CommitFrame();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
    std::vector<remote::DeviceCommit> devices;
    for (const render::DeviceCommitStatistics& device : committed->by_device) {
      devices.push_back({
          .fit = device.fit == render::CommitFit::kFits
                     ? remote::DeviceFit::kFits
                     : remote::DeviceFit::kSatOut,
          .held_bytes = device.figures.held_bytes,
      });
    }
    return devices;
  }

  std::expected<void, core::Error> FinishFrame() override {
    return session_->FinishFrame();
  }

  render::FrameStatistics FrameFigures() const override {
    return session_->statistics();
  }

  render::LoadStatistics LoadFigures() const override {
    return session_->load_statistics();
  }

 private:
  std::unique_ptr<delegate::Session> session_;
  // Where the first commit waits for the other render nodes. It is null once
  // the commit has waited, or when the commit waits for none.
  Rendezvous* meeting_;
};

// A render node that serves one run of the coordinator node of `network`. It
// runs on a thread of its own until the run ends:
// - `host` names its machine.
// - `devices` are its devices, by default one CPU device, cpu0.
// - It writes its own product files, if any, in `directory`.
// - It waits at `meeting`, if set, before its first commit.
// - It connects only once the run of `after`, if set, has ended.
// - It times its coordinator node's silence by `silence`. By default that clock
//   stands still, as StillClock says of the coordinator node's clock.
class TestRenderNode {
 public:
  TestRenderNode(cluster::InMemoryNetwork& network,
                 std::filesystem::path directory, remote::Clock clock,
                 std::vector<device::Device*> devices = {},
                 std::string host = "render-01", Rendezvous* meeting = nullptr,
                 const TestRenderNode* after = nullptr,
                 remote::Clock silence = StillClock())
      : host_(std::move(host)),
        directory_(std::move(directory)),
        devices_(devices.empty() ? std::vector<device::Device*>{&device_}
                                 : std::move(devices)),
        thread_([this, &network, clock = std::move(clock), meeting, after,
                 silence = std::move(silence)] {
          Serve(network, clock, meeting, after, silence);
          ended_.set_value();
        }) {}

  // Waits for the run to end, and gives how it ended.
  [[nodiscard]] remote::RunEnd Join() {
    thread_.join();
    return end_;
  }

  // Waits for the run to end, from a thread other than the one that joins
  // the render node.
  void AwaitEnd() const { ended_future_.wait(); }

 private:
  // Serves the run, as the class comment says.
  void Serve(cluster::InMemoryNetwork& network, const remote::Clock& clock,
             Rendezvous* meeting, const TestRenderNode* after,
             const remote::Clock& silence) {
    if (after != nullptr) {
      after->AwaitEnd();
    }
    auto link = network.Connect(cluster::Endpoint{});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    remote::RenderNode node{.host = host_, .devices = {}};
    for (const device::Device* const device : devices_) {
      node.devices.push_back({.name = std::string(device->name()),
                              .kind = device::DeviceKind::kCpu,
                              .memory_bytes = 0});
    }
    end_ = remote::ServeRun(
        *link, node,
        [this, meeting](std::string_view scene, std::string_view settings,
                        device::ProductPasses& passes)
            -> std::expected<std::unique_ptr<remote::NodeStage>, core::Error> {
          const std::scoped_lock lock(OpenUsdWork());
          auto session = delegate::OpenSession(
              scene, {.settings = std::string(settings), .passes = &passes},
              devices_);
          if (!session.has_value()) {
            return std::unexpected(session.error());
          }
          return std::make_unique<SessionStage>(std::move(*session), meeting);
        },
        clock, {}, silence);
  }

  std::string host_;
  std::filesystem::path directory_;
  device::cpu::CpuDevice device_{0};
  std::vector<device::Device*> devices_;
  remote::RunEnd end_ = remote::RunEnd::kCoordinatorNodeLost;
  // Set once the run has ended; see AwaitEnd().
  std::promise<void> ended_;
  std::shared_future<void> ended_future_ = ended_.get_future().share();
  std::thread thread_;
};

// The floats of the render var `var`, with `channels` channels of `source`.
// They come from `part`, read back from a product's file. A pixel's channels
// lie together, in the order a render buffer holds them.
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

// The floats of the attribute `name` in `part`'s header, a matrix row after
// row. The result is empty when the header has no such attribute.
std::vector<float> FloatsOf(const ext::oiio::ExrReadPart& part,
                            std::string_view name) {
  for (const ext::oiio::ExrReadAttribute& attribute : part.attributes) {
    if (attribute.name == name &&
        std::holds_alternative<std::vector<float>>(attribute.value)) {
      return std::get<std::vector<float>>(attribute.value);
    }
  }
  return {};
}

// The pixels of the color film `film` as a file shows them, four floats
// each. The film holds light as XYZ and an alpha. The file holds ACEScg.
std::vector<float> ShownOf(std::span<const float> film) {
  std::vector<float> shown(film.size());
  render::ShowPlane(render::FilmValue::kXyz, film, shown);
  return shown;
}

// The floats of `projection`'s matrix, row after row, as a file records it.
std::vector<float> FloatsOf(const math::Projectiond<math::World>& projection) {
  const auto numbers = math::RowMajor<float>(projection);
  return {numbers.begin(), numbers.end()};
}

// The floats of `transform`'s matrix, row after row, as a file records it.
std::vector<float> FloatsOf(
    const math::Transformd<math::World, math::Camera>& transform) {
  const auto numbers = math::RowMajor<float>(transform);
  return {numbers.begin(), numbers.end()};
}

// Expects `written` to equal `local` up to the rounding of a merge of
// running means. Also expects `local` to be an image, not one value
// everywhere, because any render would match a flat image.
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

// The tests of a coordinator node and its render nodes. The suite initializes
// StageRender once, before its first test.
class CoordinatorNodeTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// One render node writes the images of a local render of the same stage.
// The beauty's file also records the camera's transforms, and the
// chromaticities of ACEScg.
TEST_F(CoordinatorNodeTest, OneRenderNodeRendersTheImagesOfALocalRender) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  ASSERT_TRUE((*local)->RenderFrame().has_value());
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const auto beauty =
      ext::oiio::ReadMultipartExr((out / "beauty.exr").string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(
      VarOf(beauty->at(0), "color", render::RenderVarSource::kColor, 4),
      ShownOf((*local)->Pixels("color", 0)), "color");
  const render::RenderProduct& seen = (*local)->settings().products.at(0);
  EXPECT_EQ(FloatsOf(beauty->at(0), "worldToCamera"),
            FloatsOf(seen.world_to_camera));
  EXPECT_EQ(FloatsOf(beauty->at(0), "worldToNDC"), FloatsOf(seen.world_to_ndc));
  // The file says its colors are ACEScg: red, green, blue, then white.
  EXPECT_EQ(FloatsOf(beauty->at(0), "chromaticities"),
            (std::vector{0.713F, 0.293F, 0.165F, 0.830F, 0.128F, 0.044F,
                         0.32168F, 0.33767F}));
  const auto aux = ext::oiio::ReadMultipartExr((out / "aux.exr").string());
  ASSERT_TRUE(aux.has_value()) << aux.error().message();
  ExpectSameImage(
      VarOf(aux->at(0), "depth", render::RenderVarSource::kDepth, 1),
      (*local)->Pixels("depth", 1), "depth");
  ExpectSameImage(
      VarOf(aux->at(0), "normal", render::RenderVarSource::kNormal, 3),
      (*local)->Pixels("normal", 1), "normal");
}

// The coordinator node folds every pass of every product frame exactly once.
// Two frames of two products give four product frames. Each holds 6 passes
// of the beauty, or 3 of the aux.
TEST_F(CoordinatorNodeTest, FoldsEveryPassOfEveryProductFrameOnce) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt, 1.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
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

// Only the coordinator node writes the products. A render node resolves a
// product's relative file against its own directory, here "node". The
// render node prepares no directory for that file on its machine.
TEST_F(CoordinatorNodeTest, ARenderNodePreparesNoProductFile) {
  const std::string directory =
      std::format("coordinator-test-{}-node-output", ::getpid());
  std::string stage(kStage);
  stage.replace(stage.find("\"beauty.exr\""),
                std::string_view("\"beauty.exr\"").size(),
                std::format("\"{}/beauty.exr\"", directory));
  auto local = StageRender::Open(stage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_TRUE(std::filesystem::exists(out / directory / "beauty.exr"));
  EXPECT_FALSE(
      std::filesystem::exists((*local)->directory() / "node" / directory));
}

// The stage of kStage with the ball moving from frame 1 to frame 3. Each
// product's file is named by its frame, so every frame gives images of its
// own.
std::string MovingStage() {
  std::string stage(kStage);
  const auto replace = [&stage](std::string_view from, std::string_view to) {
    stage.replace(stage.find(from), from.size(), to);
  };
  replace("        double radius = 1\n",
          "        double radius = 1\n"
          "        double3 xformOp:translate.timeSamples = {1: (-0.5, 0, 0), "
          "2: (0, 0.2, 0), 3: (0.5, 0, 0)}\n"
          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n");
  replace("\"beauty.exr\"", "\"beauty.$F4.exr\"");
  replace("\"aux.exr\"", "\"aux.$F4.exr\"");
  return stage;
}

// Renders frame `frame` of MovingStage with `local`, numbered as a run
// numbers it. A run of the frames from 1 on numbers its frames from 0. So
// the local render takes the same samples as the run's frame.
std::expected<void, core::Error> RenderAsInRun(StageRender& local, int frame) {
  return local.RenderFrame(frame, static_cast<std::uint32_t>(frame - 1));
}

// Expects the beauty's and the aux's files of frame `frame`, which the
// coordinator node wrote in `out`, to hold the images of `local`. `local` is a
// local render of the same frame.
void ExpectFrameOf(const std::filesystem::path& out, int frame,
                   const StageRender& local) {
  const std::string number = std::format("{:04}", frame);
  const auto beauty = ext::oiio::ReadMultipartExr(
      (out / std::format("beauty.{}.exr", number)).string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(
      VarOf(beauty->at(0), "color", render::RenderVarSource::kColor, 4),
      ShownOf(local.Pixels("color", 0)),
      std::format("color of frame {}", frame));
  const auto aux = ext::oiio::ReadMultipartExr(
      (out / std::format("aux.{}.exr", number)).string());
  ASSERT_TRUE(aux.has_value()) << aux.error().message();
  ExpectSameImage(
      VarOf(aux->at(0), "depth", render::RenderVarSource::kDepth, 1),
      local.Pixels("depth", 1), std::format("depth of frame {}", frame));
}

// Each frame of a run of three frames gives the images of a local render of
// that frame. The ball moves, so a frame written with another frame's
// samples would differ.
TEST_F(CoordinatorNodeTest, RendersEachOfSeveralFramesAsALocalRenderDoes) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0, 3.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 6U);
  ASSERT_EQ(figures->render_nodes.size(), 1U);
  EXPECT_EQ(figures->render_nodes.front().commits.size(), 3U);

  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// Each frame's report carries the render node's own figures of that frame.
// The figures of frame N are:
// - the sync of N, which runs while frame N−1 renders;
// - the commit of N;
// - the render of N;
// - the load of the stage, with the first frame alone.
// The coordinator node also reports each frame once, in order, through
// frame_ended. The first frame syncs every prim, and a later frame syncs
// only the ball that moved. So a sync counted in the wrong frame shows.
TEST_F(CoordinatorNodeTest, TheFiguresOfAFrameCarryItsSyncCommitAndRender) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  std::vector<std::uint32_t> ended;
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended =
                                          [&ended](const FrameReport& report) {
                                            ended.push_back(report.frame);
                                          },
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(ended, (std::vector<std::uint32_t>{0, 1}));
  ASSERT_EQ(figures->frames.size(), 2U);

  std::vector<std::uint64_t> synced;
  for (const FrameReport& report : figures->frames) {
    ASSERT_EQ(report.render_nodes.size(), 1U);
    const RenderNodeFrame& part = report.render_nodes.front();
    EXPECT_EQ(part.host, "render-01");
    EXPECT_EQ(part.lost, RenderNodeFrame::Lost::kNo);
    ASSERT_TRUE(part.figures.has_value()) << "frame " << report.frame;
    const remote::RenderNodeFigures& own = *part.figures;
    EXPECT_EQ(own.frame, report.frame);
    EXPECT_EQ(own.load.has_value(), report.frame == 0);
    synced.push_back(own.sync.prims);
    EXPECT_GT(own.commit, render::PhaseTime(0.0));
    ASSERT_EQ(own.devices.size(), 1U);
    const remote::DeviceFigures& cpu = own.devices.front();
    EXPECT_EQ(cpu.name, "cpu0");
    EXPECT_EQ(cpu.fit, render::CommitFit::kFits);
    EXPECT_GT(cpu.commit.held_bytes, 0U);
    // The render node's one device renders every pass of each product: 6
    // of the beauty and 3 of the aux. The coordinator node folds them all from
    // the render node's films.
    ASSERT_EQ(cpu.products.size(), 2U);
    EXPECT_EQ(cpu.products.at(0).passes, 6U);
    EXPECT_EQ(cpu.products.at(1).passes, 3U);
    EXPECT_EQ(part.measures.passes, 9U);
    EXPECT_GT(part.measures.received_bytes, 0U);
    EXPECT_GT(own.peak_rss_bytes, 0U);
    ASSERT_EQ(report.products.size(), 2U);
    EXPECT_EQ(report.products.at(0).samples_per_pixel, 6U);
    EXPECT_EQ(report.products.at(0).write.files, 1U);
    EXPECT_GT(report.products.at(0).write.bytes, 0U);
  }
  ASSERT_EQ(synced.size(), 2U);
  EXPECT_GT(synced.at(0), synced.at(1));
  EXPECT_GT(synced.at(1), 0U);
}

// A CPU device that runs out of memory at its commit number `runs_out`,
// counted from 0. That commit fails with kResourceExhausted, as on a device
// whose memory fills halfway through. The device counts the products it
// renders after each commit it is given.
class TightDevice final : public device::Device {
 public:
  explicit TightDevice(std::uint32_t runs_out) : runs_out_(runs_out) {}

  [[nodiscard]] std::string_view name() const override { return "cpu1"; }

  std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override {
    const bool runs_out = renders_.size() == runs_out_;
    renders_.push_back(0);
    if (runs_out) {
      return std::unexpected(core::Error(core::ErrorCode::kResourceExhausted,
                                         "the frame does not fit"));
    }
    return inner_.Commit(changes);
  }

  [[nodiscard]] device::CommitFigures last_commit() const override {
    return inner_.last_commit();
  }

  std::expected<void, core::Error> Render(const device::FrameParameters& frame,
                                          device::PassCounter& passes,
                                          device::HostFilm& film,
                                          device::BatchLog& batches) override {
    ++renders_.back();
    return inner_.Render(frame, passes, film, batches);
  }

  // The products the device renders after each commit it is given, in the
  // order of the commits. There is one entry per change set it is given.
  [[nodiscard]] const std::vector<int>& renders() const { return renders_; }

 private:
  device::cpu::CpuDevice inner_{0};
  std::uint32_t runs_out_;
  // See renders().
  std::vector<int> renders_;
};

// A device that runs out of memory during a commit sits out the rest of the
// run. The device holds at most a part of that frame's render data. The
// delegate keeps no host copy to give it the rest. So the device gets no
// change set and no pass again. The render node's other device renders
// every frame.
TEST_F(CoordinatorNodeTest, ADeviceThatRunsOutOfMemorySitsOutTheRestOfTheRun) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  device::cpu::CpuDevice first(0);
  TightDevice tight(1);
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock(),
                      {&first, &tight});
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0, 3.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // cpu1 runs out of memory at the second frame. It sits out the second and
  // the third frames: it gets no third change set, and renders no pass of
  // either frame.
  const std::vector<remote::CommittedFrame>& commits =
      figures->render_nodes.front().commits;
  ASSERT_EQ(commits.size(), 3U);
  for (std::size_t frame = 0; frame < commits.size(); ++frame) {
    ASSERT_EQ(commits.at(frame).devices.size(), 2U);
    EXPECT_EQ(commits.at(frame).devices.at(0).fit, remote::DeviceFit::kFits);
    EXPECT_EQ(
        commits.at(frame).devices.at(1).fit,
        frame == 0 ? remote::DeviceFit::kFits : remote::DeviceFit::kSatOut);
  }
  ASSERT_EQ(tight.renders().size(), 2U);
  EXPECT_EQ(tight.renders().at(1), 0);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded, samples) << product.file;
  }
  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// The run fails, naming the frame, when a frame's render data fits no
// device of any render node. Each render node asks for passes only for its
// devices that fit. So no render node asks for that frame's passes, and
// heartbeats keep every render node in the run. The coordinator node holds each
// render node's fit from its kCommitted. It fails the run rather than wait
// for passes that no render node asks for. The frame before, which fits, is
// written. Both render nodes meet before their first commit, so each
// renders the first frame and runs out of memory at the second.
TEST_F(CoordinatorNodeTest, AFrameThatFitsNoDeviceOfAnyRenderNodeFailsTheRun) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TightDevice first(1);
  TightDevice second(1);
  Rendezvous meeting(2);
  TestRenderNode one(network, (*local)->directory() / "one", clock.AsClock(),
                     {&first}, "render-01", &meeting);
  TestRenderNode two(network, (*local)->directory() / "two", clock.AsClock(),
                     {&second}, "render-02", &meeting);
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0, 3.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_NE(one.Join(), remote::RunEnd::kRunEnded);
  EXPECT_NE(two.Join(), remote::RunEnd::kRunEnded);
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), core::ErrorCode::kResourceExhausted);
  EXPECT_TRUE(figures.error().message().contains("frame 2 fits no device"))
      << figures.error().message();
  // Each device runs out of memory at frame 2, and gets no change set after
  // it.
  for (const TightDevice* device : {&first, &second}) {
    ASSERT_EQ(device->renders().size(), 2U);
    EXPECT_EQ(device->renders().at(1), 0);
  }
  EXPECT_TRUE(std::filesystem::exists(out / "beauty.0001.exr"));
  EXPECT_FALSE(std::filesystem::exists(out / "beauty.0003.exr"));
}

// The run's figures name the render node that joined, its host and its
// devices, and the time it took to load the stage.
TEST_F(CoordinatorNodeTest, KnowsTheRenderNodeThatJoinedAndItsLoad) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->render_nodes.size(), 1U);
  const RenderNodeRun& joined = figures->render_nodes.front();
  EXPECT_EQ(joined.number, 1U);
  EXPECT_EQ(joined.host, "render-01");
  ASSERT_EQ(joined.devices.size(), 1U);
  EXPECT_EQ(joined.devices.front().name, "cpu0");
  // The clock steps once between the two reads that time the load.
  EXPECT_EQ(joined.load_time, std::chrono::seconds(1));
}

// The coordinator node reserves, for each product, the memory of two films of
// that product's largest frame. A run whose resolution grows shows that it
// sizes them by the largest frame, not the first.
TEST_F(CoordinatorNodeTest, ReservesTwoFilmsOfEachProductsLargestFrame) {
  // The resolution grows from 24 × 16 at frame 1 to 32 × 20 at frame 2.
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
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // Two films of 32 × 20 pixels of float32 per product. A pixel holds its
  // count, then 4 channels: the beauty's color, or the aux's depth and
  // normal.
  constexpr std::uint64_t kLargest = 32 * 20 * (1 + 4) * sizeof(float);
  EXPECT_EQ(figures->film_bytes,
            (std::vector<std::uint64_t>{2 * kLargest, 2 * kLargest}));
}

// The payload of the next message on `connection`, within a few seconds.
// The message must be of `kind`. The coordinator node's heartbeats are skipped.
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
    if (received->status == cluster::ReceiveStatus::kMessage &&
        received->kind != cluster::MessageKind::kHeartbeat) {
      EXPECT_EQ(received->kind, kind)
          << cluster::MessageKindName(received->kind);
      return {received->payload.begin(), received->payload.end()};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ADD_FAILURE() << "no " << cluster::MessageKindName(kind);
  return {};
}

// Whether `connection` receives no message for a while. The coordinator node's
// heartbeats do not count.
bool StaysQuiet(cluster::Connection& connection) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (received.has_value() &&
        received->status == cluster::ReceiveStatus::kMessage &&
        received->kind == cluster::MessageKind::kHeartbeat) {
      continue;
    }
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

// Sends `floats` floats of 0.5 on `connection`, split into `chunks`
// kFilmChunk messages of product frame `product`.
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

// Sends on `connection` the header of a film of `product`. The film holds
// the passes of `ranges` in `floats` floats.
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

// The coordinator node grants a second buffer of a product frame only once the
// first has folded. A scripted render node announces a second buffer while it
// is still sending the first.
TEST_F(CoordinatorNodeTest,
       LetsASecondFilmOfAProductFrameGoOnlyOnceTheFirstFolds) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .directory = out.string(),
                             .time_codes = {std::nullopt},
                             .display = nullptr,
                             .writing = {},
                             .frame_ended = {},
                         },
                         StillClock());
  });
  auto link = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  cluster::Connection& connection = *link->control;

  // The scripted render node joins with one device and commits the frame.
  // It then takes all six passes of the beauty, one block of one pass at a
  // time. The passes of the aux wait until the beauty's passes fold.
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
  for (int request = 0; request < 6; ++request) {
    ASSERT_TRUE(
        remote::Send(connection, remote::PassRequest{.frame = 0}).has_value());
    const auto block =
        remote::ReadBlock(Expect(connection, cluster::MessageKind::kBlock));
    ASSERT_TRUE(block.has_value());
    ASSERT_FALSE(block->passes.IsEmpty());
  }

  // The render node sends half of the beauty's first film, then announces a
  // second buffer. The second buffer waits until the first has folded.
  // A film of 24 × 16 pixels holds each pixel's count, then its 4 channels.
  constexpr std::uint64_t kFloats = 24 * 16 * (1 + 4);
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
  // Every pass of the beauty is folded. An empty block says none is left.
  EXPECT_TRUE(
      remote::ReadBlock(Expect(connection, cluster::MessageKind::kBlock))
          ->passes.IsEmpty());

  const remote::ProductFrame aux{.frame = 0, .product = 1};
  ASSERT_TRUE(
      remote::Send(connection, remote::FilmReady{.product = aux}).has_value());
  Expect(connection, cluster::MessageKind::kFilmSend);
  SendHead(connection, aux, {{.first = 0, .end = 3}}, kFloats);
  SendChunks(connection, aux, kFloats, 1);
  Expect(connection, cluster::MessageKind::kBlock);
  Expect(connection, cluster::MessageKind::kEnd);
  // The render node closes without sending figures. The coordinator node waits
  // for none.
  connection.Close();
  coordinating.join();

  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 2U);
  EXPECT_EQ(figures->products.at(0).films, 2U);
  EXPECT_EQ(figures->products.at(0).folded,
            device::PassRanges({{.first = 0, .end = 6}}));
  EXPECT_EQ(figures->products.at(1).films, 1U);
}

// The coordinator node grants no film of a product while it writes that
// product's previous frame. The product film is still being written, so a
// fold into it must wait.
TEST_F(CoordinatorNodeTest,
       LetsNoFilmOfAProductGoWhileTheFrameBeforeIsWritten) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  // The write of frame 0 waits until the test releases it.
  std::mutex mutex;
  std::condition_variable changed;
  bool writing = false;
  bool written = false;
  const FrameWriting hold = [&](std::uint32_t frame) {
    if (frame != 0) {
      return;
    }
    std::unique_lock lock(mutex);
    writing = true;
    changed.notify_all();
    changed.wait(lock, [&] { return written; });
  };
  cluster::InMemoryNetwork network;
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .directory = out.string(),
                             .time_codes = {1.0, 2.0},
                             .display = nullptr,
                             .writing = hold,
                             .frame_ended = {},
                         },
                         StillClock());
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
  // A film of 24 × 16 pixels holds each pixel's count, then its 4 channels.
  constexpr std::uint64_t kFloats = 24 * 16 * (1 + 4);
  // The render node sends frame 0 whole, in one film of each product.
  Expect(connection, cluster::MessageKind::kFrame);
  for (const std::uint32_t product : {0U, 1U}) {
    const remote::ProductFrame frame0{.frame = 0, .product = product};
    ASSERT_TRUE(remote::Send(connection, remote::FilmReady{.product = frame0})
                    .has_value());
    Expect(connection, cluster::MessageKind::kFilmSend);
    SendHead(connection, frame0, {{.first = 0, .end = product == 0 ? 6U : 3U}},
             kFloats);
    SendChunks(connection, frame0, kFloats, 1);
    // The product frame is folded whole, so it has no pass left.
    Expect(connection, cluster::MessageKind::kBlock);
  }

  // The coordinator node announces frame 1 as the write of frame 0 starts. The
  // film of frame 1's beauty waits until that write ends.
  const auto announced =
      remote::ReadFrame(Expect(connection, cluster::MessageKind::kFrame));
  ASSERT_TRUE(announced.has_value());
  EXPECT_EQ(announced->frame, 1U);
  EXPECT_EQ(announced->products,
            (std::vector<std::string>{"/Render/beauty", "/Render/aux"}));
  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return writing; });
  }
  const remote::ProductFrame beauty{.frame = 1, .product = 0};
  ASSERT_TRUE(remote::Send(connection, remote::FilmReady{.product = beauty})
                  .has_value());
  EXPECT_TRUE(StaysQuiet(connection));
  {
    const std::scoped_lock lock(mutex);
    written = true;
  }
  changed.notify_all();
  const auto granted = remote::ReadFilmGrant(
      Expect(connection, cluster::MessageKind::kFilmSend));
  ASSERT_TRUE(granted.has_value());
  EXPECT_EQ(granted->product, beauty);
  SendHead(connection, beauty, {{.first = 0, .end = 6}}, kFloats);
  SendChunks(connection, beauty, kFloats, 1);
  Expect(connection, cluster::MessageKind::kBlock);
  const remote::ProductFrame aux{.frame = 1, .product = 1};
  ASSERT_TRUE(
      remote::Send(connection, remote::FilmReady{.product = aux}).has_value());
  Expect(connection, cluster::MessageKind::kFilmSend);
  SendHead(connection, aux, {{.first = 0, .end = 3}}, kFloats);
  SendChunks(connection, aux, kFloats, 1);
  Expect(connection, cluster::MessageKind::kBlock);
  Expect(connection, cluster::MessageKind::kEnd);
  // The render node closes without sending figures. The coordinator node waits
  // for none.
  connection.Close();
  coordinating.join();

  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.size(), 4U);
}

// Two render nodes that share the passes of each frame write the images of
// a local render of the same stage.
TEST_F(CoordinatorNodeTest, TwoRenderNodesRenderTheImagesOfALocalRender) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  Rendezvous meeting(2);
  TestRenderNode first(network, (*local)->directory() / "first",
                       clock.AsClock(), {}, "render-01", &meeting);
  TestRenderNode second(network, (*local)->directory() / "second",
                        clock.AsClock(), {}, "render-02", &meeting);
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {1.0, 2.0},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(first.Join(), remote::RunEnd::kRunEnded);
  EXPECT_EQ(second.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // Both render nodes join before either renders a pass. Which one renders
  // which pass depends on when each asks. The scripted render nodes of
  // tests/coordinator/blocks_test.cc pin that down.
  EXPECT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->turned_away.empty());
  ASSERT_EQ(figures->products.size(), 4U);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded, samples) << product.file;
    EXPECT_EQ(product.folded,
              device::PassRanges({{.first = 0, .end = samples}}))
        << product.file;
  }
  for (const int frame : {1, 2}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// A CPU device that asks the run to suspend in the middle of a frame. The
// device asks as it starts the second product of the second frame it
// commits. That point belongs to the render node, whatever the machine's
// speed.
//
// The coordinator node hands out passes in the order of the products. By that
// point, every pass of the first product is handed out and rendered. The
// second product is at most one block in. Once asked to stop, the run hands
// out no more passes (Coordinate).
//
// A request from the display, as a film of the frame folds, could come too
// late. On a machine with a slow write of the frame before, the frame's
// films wait for that write. Meanwhile, the render node renders every pass
// of the frame.
class SuspendingDevice final : public device::Device {
 public:
  // Asks `control` to suspend. `control` outlives the device.
  explicit SuspendingDevice(render::RunControl& control) : control_(&control) {}

  [[nodiscard]] std::string_view name() const override { return inner_.name(); }

  std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override {
    commits_.fetch_add(1);
    return inner_.Commit(changes);
  }

  [[nodiscard]] device::CommitFigures last_commit() const override {
    return inner_.last_commit();
  }

  std::expected<void, core::Error> Render(const device::FrameParameters& frame,
                                          device::PassCounter& passes,
                                          device::HostFilm& film,
                                          device::BatchLog& batches) override {
    // The second product, aux, is the one of 3 samples per pixel.
    if (commits_.load() == 2 && frame.samples_per_pixel == 3) {
      control_->Request(render::RunStop::kSuspend);
    }
    return inner_.Render(frame, passes, film, batches);
  }

 private:
  // The control of the run that the device asks to suspend.
  render::RunControl* control_;
  // The device that renders, cpu0.
  device::cpu::CpuDevice inner_{0};
  // The count of frames committed so far.
  std::atomic<int> commits_{0};
};

// The checkpoints of a run that writes its products in `out`, and starts as
// `start` says.
RunCheckpoints CheckpointsIn(const std::filesystem::path& out, RunStart start) {
  return {
      .path = (out / "checkpoint").string(),
      .interval = std::chrono::hours(1),
      .version = "test",
      .commit = "test",
      .start = start,
  };
}

// A run suspended and resumed by other render nodes writes the images of a
// local render. One render node suspends the run in the middle of its
// second frame. Two render nodes resume it. Across the two processes, every
// pass of the second frame is folded once.
TEST_F(CoordinatorNodeTest,
       ASuspendedRunResumedByOtherRenderNodesRendersTheSame) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  {
    cluster::InMemoryNetwork network;
    SteppedClock clock;
    render::RunControl control;
    SuspendingDevice suspending(control);
    TestRenderNode node(network, (*local)->directory() / "node",
                        clock.AsClock(), {&suspending});
    const auto figures =
        Coordinate(network,
                   {
                       .scene = (*local)->scene().string(),
                       .settings = {},
                       .directory = out.string(),
                       .time_codes = {1.0, 2.0},
                       .display = nullptr,
                       .writing = {},
                       .frame_ended = {},
                       .checkpoints = CheckpointsIn(out, RunStart::kNew),
                       .control = &control,
                   },
                   StillClock());
    EXPECT_EQ(node.Join(), remote::RunEnd::kLeft);
    ASSERT_TRUE(figures.has_value()) << figures.error().message();
    EXPECT_EQ(figures->stopped, render::RunStop::kSuspend);
    // The first frame is written. The second frame is in the checkpoint,
    // with part of it rendered.
    ASSERT_EQ(figures->products.size(), 2U);
    const auto stored = resume::ReadCheckpoint((out / "checkpoint").string());
    ASSERT_TRUE(stored.has_value()) << stored.error().message();
    EXPECT_EQ(stored->frame.time_code, 2.0);
    std::uint64_t held = 0;
    for (const render::CheckpointProduct& product : stored->frame.products) {
      held += product.ranges.passes();
    }
    EXPECT_GT(held, 0U);
    EXPECT_LT(held, 6U + 3U);
  }

  // Before it renders, the resume says what the checkpoint holds of each
  // of the frame's two products.
  const auto stored = resume::ReadCheckpoint((out / "checkpoint").string());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored->frame.products.size(), 2U);
  const render::CheckpointProduct& beauty = stored->frame.products.front();
  const render::CheckpointProduct& aux = stored->frame.products.back();
  const std::string resuming = std::format(
      "Resuming the run in '{}' from its checkpoint, at frame 2, which holds "
      "{} of the 6 passes of {}, {} of the 3 passes of {}",
      out.string(), beauty.ranges.passes(), beauty.file, aux.ranges.passes(),
      aux.file);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  Rendezvous meeting(2);
  TestRenderNode first(network, (*local)->directory() / "first",
                       clock.AsClock(), {}, "render-01", &meeting);
  TestRenderNode second(network, (*local)->directory() / "second",
                        clock.AsClock(), {}, "render-02", &meeting);
  const core::testing::LogCapture capture;
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .directory = out.string(),
                     .time_codes = {1.0, 2.0},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                     .checkpoints = CheckpointsIn(out, RunStart::kResume),
                     .control = nullptr,
                 },
                 StillClock());
  const std::string logged = capture.Text();
  EXPECT_TRUE(logged.contains(resuming)) << resuming << "\n" << logged;
  EXPECT_EQ(first.Join(), remote::RunEnd::kRunEnded);
  EXPECT_EQ(second.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, render::RunStop::kNone);
  EXPECT_EQ(figures->render_nodes.size(), 2U);
  // Only the second frame renders, and every pass of it is folded once.
  ASSERT_EQ(figures->products.size(), 2U);
  for (const ProductFrameFigures& product : figures->products) {
    EXPECT_EQ(product.frame, 1U);
    const std::uint32_t samples = product.product == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded, samples) << product.file;
    EXPECT_EQ(product.folded,
              device::PassRanges({{.first = 0, .end = samples}}))
        << product.file;
  }
  EXPECT_FALSE(std::filesystem::exists(out / "checkpoint"));
  for (const int frame : {1, 2}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// A frame whose write fails ends the run with the write's error, and the run
// resumes at that frame. The failure ends the run while the next frame
// renders. The frame is not reported as written. The checkpoint holds the
// frame:
// - The product written before the failure holds no pass. By then its
//   product film belongs to the next frame.
// - The product whose write failed is folded whole.
// The same run, started again, then writes every frame.
TEST_F(CoordinatorNodeTest, AFrameWhoseWriteFailsEndsTheRunWhichResumesAtIt) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  // The path of the first frame's second product is a directory that holds
  // a file by the time of the write. No file is renamed over it.
  const std::filesystem::path blocked = out / "aux.0001.exr";
  {
    cluster::InMemoryNetwork network;
    SteppedClock clock;
    TestRenderNode node(network, (*local)->directory() / "node",
                        clock.AsClock());
    std::vector<std::uint32_t> ended;
    const auto figures =
        Coordinate(network,
                   {
                       .scene = (*local)->scene().string(),
                       .settings = {},
                       .directory = out.string(),
                       .time_codes = {1.0, 2.0, 3.0},
                       .display = nullptr,
                       .writing =
                           [&blocked](std::uint32_t frame) {
                             if (frame == 0) {
                               std::filesystem::create_directories(blocked);
                               std::ofstream(blocked / "held") << "held";
                             }
                           },
                       .frame_ended =
                           [&ended](const FrameReport& report) {
                             ended.push_back(report.frame);
                           },
                       .checkpoints = CheckpointsIn(out, RunStart::kNew),
                       .control = nullptr,
                   },
                   StillClock());
    EXPECT_NE(node.Join(), remote::RunEnd::kRunEnded);
    ASSERT_FALSE(figures.has_value());
    EXPECT_TRUE(figures.error().message().contains("aux.0001.exr"))
        << figures.error().message();
    EXPECT_TRUE(ended.empty()) << "frame " << ended.front() << " reported";
    // Nothing after the failed frame is written. The run stops at the round
    // that finds the failure, and gives up the frame after.
    EXPECT_FALSE(std::filesystem::exists(out / "beauty.0002.exr"));
    EXPECT_FALSE(std::filesystem::exists(out / "aux.0002.exr"));
    EXPECT_FALSE(std::filesystem::exists(out / "beauty.0003.exr"));

    const auto stored = resume::ReadCheckpoint((out / "checkpoint").string());
    ASSERT_TRUE(stored.has_value()) << stored.error().message();
    EXPECT_EQ(stored->frame.time_code, 1.0);
    ASSERT_EQ(stored->frame.products.size(), 2U);
    EXPECT_EQ(stored->frame.products.front().ranges.passes(), 0U);
    EXPECT_EQ(stored->frame.products.back().ranges.passes(), 3U);
  }

  std::filesystem::remove_all(blocked);
  cluster::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "again",
                      clock.AsClock());
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .directory = out.string(),
                     .time_codes = {1.0, 2.0, 3.0},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                     .checkpoints = CheckpointsIn(out, RunStart::kResume),
                     .control = nullptr,
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_FALSE(std::filesystem::exists(out / "checkpoint"));
  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// A run without a cluster fails once the render node it awaits is gone. The
// run counts on the render node that its command starts. When that render
// node ends before it joins, no connection of the coordinator node closes. So
// the run asks whether the render node may still join. Once it may not, the run
// fails and says why, rather than wait for a render node that never comes.
TEST_F(CoordinatorNodeTest,
       FailsWithoutAClusterOnceTheRenderNodeAwaitedIsGone) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  int asked = 0;
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                      .cluster = Cluster::kNo,
                                      .checkpoints = std::nullopt,
                                      .control = nullptr,
                                      .awaited =
                                          [&asked] {
                                            asked += 1;
                                            return asked < 3 ? Awaited::kMayJoin
                                                             : Awaited::kGone;
                                          },
                                  },
                                  StillClock());
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), core::ErrorCode::kUnavailable);
  EXPECT_TRUE(figures.error().message().contains("ended without joining it"))
      << figures.error().message();
  EXPECT_EQ(asked, 3);
  EXPECT_FALSE(std::filesystem::exists(out / "beauty.exr"));
}

// The coordinator node closes the stage before the run begins. It opens the
// stage, with payloads loaded, only to read the settings of every frame and
// digest the layers. So the coordinator node never holds a composed scene
// beside a render node's. The test's scene has a payload that no other stage of
// the test opens. The run asks after the render node it awaits only once the
// run has begun. By then, the payload is gone from OpenUSD's layer registry.
TEST_F(CoordinatorNodeTest, ClosesTheStageBeforeTheRunBegins) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path directory = (*local)->directory() / "closed";
  std::filesystem::create_directories(directory);
  const std::filesystem::path payload = directory / "ball.usda";
  std::ofstream(payload) << R"(#usda 1.0
(
    defaultPrim = "ball"
)

def Sphere "ball"
{
    double radius = 1
}
)";
  const std::filesystem::path scene = directory / "scene.usda";
  std::string text(kStage);
  const std::string ball = "    def Sphere \"ball\"\n";
  const std::size_t at = text.find(ball);
  ASSERT_NE(at, std::string::npos);
  text.insert(
      at, "    def \"payloaded\" (payload = @./ball.usda@)\n    {\n    }\n\n");
  std::ofstream(scene) << text;
  // The payload's path names the layer that the stage loads. The layer is
  // open while a stage of the scene is open, and closes with that stage.
  {
    const auto held = ext::usd::Scene::Open(scene.string());
    ASSERT_TRUE(held.has_value()) << held.error().message();
    ASSERT_TRUE(test_support::LayerIsOpen(payload.string()));
  }
  ASSERT_FALSE(test_support::LayerIsOpen(payload.string()));

  cluster::InMemoryNetwork network;
  std::optional<bool> payload_open;
  const auto figures = Coordinate(
      network,
      {
          .scene = scene.string(),
          .settings = {},
          .directory = directory.string(),
          .time_codes = {std::nullopt},
          .display = nullptr,
          .writing = {},
          .frame_ended = {},
          .cluster = Cluster::kNo,
          .checkpoints = std::nullopt,
          .control = nullptr,
          .awaited =
              [&payload_open, &payload] {
                if (!payload_open.has_value()) {
                  payload_open = test_support::LayerIsOpen(payload.string());
                }
                return Awaited::kGone;
              },
      },
      StillClock());
  ASSERT_FALSE(figures.has_value());
  EXPECT_TRUE(figures.error().message().contains("ended without joining it"))
      << figures.error().message();
  ASSERT_TRUE(payload_open.has_value());
  EXPECT_FALSE(*payload_open);
}

// A joining render node holds a run without a cluster, even when the render
// node the run counts on is gone. The joining render node is connected and
// not joined yet, as one that opens a large stage is. The run asks nothing
// while a render node joins. It fails only once that render node is gone
// too.
TEST_F(CoordinatorNodeTest, AJoiningRenderNodeHoldsARunWhoseAwaitedIsGone) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  auto joining = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(joining.has_value()) << joining.error().message();
  std::atomic<int> asked{0};
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::atomic<bool> ended{false};
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .directory = out.string(),
                             .time_codes = {std::nullopt},
                             .display = nullptr,
                             .writing = {},
                             .frame_ended = {},
                             .cluster = Cluster::kNo,
                             .checkpoints = std::nullopt,
                             .control = nullptr,
                             .awaited =
                                 [&asked] {
                                   asked += 1;
                                   return Awaited::kGone;
                                 },
                         },
                         StillClock());
    ended = true;
  });
  // The kRun message the render node is sent, which it never answers. A
  // connection in memory never waits, so the test polls until it comes.
  std::optional<cluster::MessageKind> first;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!first.has_value() && std::chrono::steady_clock::now() < deadline) {
    const auto received =
        joining->control->Receive(std::chrono::milliseconds(0));
    ASSERT_TRUE(received.has_value()) << received.error().message();
    if (received->status == cluster::ReceiveStatus::kMessage) {
      first = received->kind;
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  EXPECT_EQ(first, cluster::MessageKind::kRun);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(ended) << "the run failed while a render node joined it";
  EXPECT_EQ(asked, 0);

  joining->control->Close();
  coordinating.join();
  ASSERT_FALSE(figures.has_value());
  EXPECT_TRUE(figures.error().message().contains("ended without joining it"))
      << figures.error().message();
  EXPECT_GT(asked, 0);
}

// A CPU device whose render fails, as on a device that loses its GPU.
class FailingDevice final : public device::Device {
 public:
  [[nodiscard]] std::string_view name() const override { return "cpu1"; }

  std::expected<void, core::Error> Commit(
      const device::ChangeSet& changes) override {
    return inner_.Commit(changes);
  }

  [[nodiscard]] device::CommitFigures last_commit() const override {
    return inner_.last_commit();
  }

  std::expected<void, core::Error> Render(
      const device::FrameParameters& /*frame*/, device::PassCounter& /*passes*/,
      device::HostFilm& /*film*/, device::BatchLog& /*batches*/) override {
    return std::unexpected(
        core::Error(core::ErrorCode::kInternal, "cpu1: an injected failure"));
  }

 private:
  device::cpu::CpuDevice inner_{1};
};

// A render node whose device fails leaves the run and says why. The other
// render node renders every pass. The run writes the images of a local
// render of the same stage.
TEST_F(CoordinatorNodeTest,
       ARenderNodeWhoseDeviceFailsLeavesAndTheRenderGoesOn) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  ASSERT_TRUE((*local)->RenderFrame().has_value());
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  cluster::InMemoryNetwork network;
  SteppedClock clock;
  FailingDevice failing_device;
  TestRenderNode failing(network, (*local)->directory() / "failing",
                         clock.AsClock(), {&failing_device}, "render-01");
  // The second render node joins once the first has left. So the first,
  // alone, is handed a pass, and that pass fails. If both joined at once,
  // the second could render every pass before the first asked for one.
  TestRenderNode other(network, (*local)->directory() / "other",
                       clock.AsClock(), {}, "render-02", nullptr, &failing);
  // The run has a cluster, so it waits for the second render node once the
  // first has left.
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                      .cluster = Cluster::kYes,
                                  },
                                  StillClock());
  EXPECT_EQ(failing.Join(), remote::RunEnd::kFailed);
  EXPECT_EQ(other.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->render_nodes.size(), 2U);
  for (const RenderNodeRun& node : figures->render_nodes) {
    if (node.host == "render-01") {
      EXPECT_NE(node.gone.find("cpu1: an injected failure"), std::string::npos)
          << node.gone;
    } else {
      EXPECT_TRUE(node.gone.empty()) << node.gone;
    }
  }
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded, samples) << product.file;
  }
  const auto beauty =
      ext::oiio::ReadMultipartExr((out / "beauty.exr").string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(
      VarOf(beauty->at(0), "color", render::RenderVarSource::kColor, 4),
      ShownOf((*local)->Pixels("color", 0)), "color");
}

// A coordinator node of one frame of `local`'s stage, on a thread of its own.
// It writes its products in `out`.
class CoordinatorNodeThread {
 public:
  CoordinatorNodeThread(cluster::InMemoryNetwork& network,
                        const StageRender& local,
                        const std::filesystem::path& out)
      : thread_([this, &network, scene = local.scene().string(),
                 directory = out.string()] {
          figures_ = Coordinate(network,
                                {
                                    .scene = scene,
                                    .settings = {},
                                    .directory = directory,
                                    .time_codes = {std::nullopt},
                                    .display = nullptr,
                                    .writing = {},
                                    .frame_ended = {},
                                },
                                StillClock());
        }) {}

  // Waits for the run to end, and gives what it did.
  std::expected<RunFigures, core::Error> Join() {
    thread_.join();
    return figures_;
  }

 private:
  std::expected<RunFigures, core::Error> figures_ =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread thread_;
};

// Joins a coordinator node of kStage as a render node whose stage identity
// `change` alters. Expects the coordinator node to refuse it for the reason
// that `reason` gives of the coordinator node's identity. The run then goes on
// with a render node of the same stage.
void ExpectRefused(
    const std::function<void(render::StageIdentity&)>& change,
    const std::function<std::string(const render::StageIdentity&)>& reason) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  cluster::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  cluster::Connection& connection = *link->control;
  Expect(connection, cluster::MessageKind::kRun);
  auto identity = (*local)->Identity();
  ASSERT_TRUE(identity.has_value()) << identity.error().message();
  const std::string refused_for = reason(*identity);
  change(*identity);
  ASSERT_TRUE(remote::Send(connection,
                           remote::NodeJoin{
                               .host = "render-07",
                               .devices = {{.name = "cpu0",
                                            .kind = device::DeviceKind::kCpu,
                                            .memory_bytes = 0}},
                               .identity = *std::move(identity),
                               .load_time = {},
                           })
                  .has_value());
  const auto refusal =
      remote::ReadRefusal(Expect(connection, cluster::MessageKind::kRefused));
  ASSERT_TRUE(refusal.has_value());
  EXPECT_EQ(refusal->reason, refused_for);

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(figures->turned_away.front().number, 1U);
  EXPECT_EQ(figures->turned_away.front().host, "render-07");
  EXPECT_EQ(figures->turned_away.front().reason, refused_for);
  ASSERT_EQ(figures->render_nodes.size(), 1U);
  EXPECT_EQ(figures->render_nodes.front().number, 2U);
}

// The coordinator node refuses a render node whose stage has a layer of another
// digest, and names the layer.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherLayersDigest) {
  ExpectRefused(
      [](render::StageIdentity& identity) {
        ASSERT_FALSE(identity.layers.empty());
        identity.layers.front().sha1 = std::string(40, '0');
      },
      [](const render::StageIdentity& coordinator_node) {
        return "another layers' digest: " +
               coordinator_node.layers.front().identifier + " differs";
      });
}

// The coordinator node refuses a render node whose colors convert through
// another OpenColorIO config, and names both configs.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherColorConfiguration) {
  const auto config = render::ThisColorConfig();
  ASSERT_TRUE(config.has_value()) << config.error().message();
  ExpectRefused(
      [](render::StageIdentity& identity) {
        identity.color_config = {.source = "/studio/config.ocio",
                                 .sha1 = std::string(40, '0')};
      },
      [&config](const render::StageIdentity& /*coordinator_node*/) {
        return "another $OCIO: the coordinator node's is " + config->source +
               ", the render node's /studio/config.ocio";
      });
}

// The greetings refuse a render node of another build, and each end names
// both builds. The run goes on with a render node of this build.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherBuild) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  cluster::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  const cluster::Build build{.version = "0.0.1", .commit = "0123456789abcdef"};
  const core::testing::LogCapture capture;
  const auto older = network.ConnectAs(cluster::Endpoint{}, build);
  const std::string build_warning = capture.Text();
  ASSERT_FALSE(older.has_value());
  EXPECT_NE(older.error().message().find("0123456789abcdef"),
            std::string_view::npos)
      << older.error().message();
  EXPECT_NE(build_warning.find("0123456789abcdef"), std::string::npos)
      << build_warning;

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

// A render node that cannot open the scene at the run's path leaves instead
// of joining, and says why. The coordinator node keeps the reason. The run goes
// on with a render node that can open the scene.
TEST_F(CoordinatorNodeTest, ARenderNodeThatCannotOpenTheSceneTakesNoPart) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  cluster::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(cluster::Endpoint{});
  ASSERT_TRUE(link.has_value()) << link.error().message();
  const remote::RunEnd end = remote::ServeRun(
      *link, {.host = "render-09", .devices = {}},
      [](std::string_view, std::string_view, device::ProductPasses&)
          -> std::expected<std::unique_ptr<remote::NodeStage>, core::Error> {
        return std::unexpected(
            core::Error(core::ErrorCode::kNotFound, "no such file"));
      });
  EXPECT_EQ(end, remote::RunEnd::kFailed);

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(
      figures->turned_away.front().reason,
      std::format("cannot open {}: no such file", (*local)->scene().string()));
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

// A render node stays in the run while the coordinator node's last write takes
// longer than kSilence. The coordinator node's thread blocks on the write of
// the last frame, as a slow denoise and write would. The heartbeats go on from
// a thread of their own. The render node times its coordinator node's silence
// on the same clock. So it stays in the run, receives kEnd, and sends its
// figures of that frame.
TEST_F(CoordinatorNodeTest, ARenderNodeOutlastsALastWriteLongerThanTheSilence) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  // The write of the frame waits until the test releases it.
  std::mutex mutex;
  std::condition_variable changed;
  bool writing = false;
  bool written = false;
  const FrameWriting hold = [&](std::uint32_t /*frame*/) {
    std::unique_lock lock(mutex);
    writing = true;
    changed.notify_all();
    changed.wait(lock, [&] { return written; });
  };
  cluster::InMemoryNetwork network;
  SteppedClock clock;
  // The liveness clock stands still, as StillClock does, until the write
  // starts.
  scripted::ManualClock liveness;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock(),
                      {}, "render-01", nullptr, nullptr, liveness.AsClock());
  std::expected<RunFigures, core::Error> figures =
      std::unexpected(core::Error(core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .directory = out.string(),
                             .time_codes = {std::nullopt},
                             .display = nullptr,
                             .writing = hold,
                             .frame_ended = {},
                         },
                         liveness.AsClock());
  });
  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return writing; });
  }
  // The test moves the clock past kSilence, one heartbeat interval at a
  // time. Each step waits in real time, so each heartbeat reaches the
  // render node before the next is due.
  constexpr std::chrono::milliseconds kRealBeat{500};
  for (auto held = std::chrono::seconds(0);
       held <= remote::kSilence + remote::kHeartbeatInterval;
       held += remote::kHeartbeatInterval) {
    liveness.Advance(remote::kHeartbeatInterval);
    std::this_thread::sleep_for(kRealBeat);
  }
  {
    const std::scoped_lock lock(mutex);
    written = true;
  }
  changed.notify_all();
  coordinating.join();

  EXPECT_EQ(node.Join(), remote::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const RenderNodeFrame& stayed = figures->frames.front().render_nodes.front();
  EXPECT_EQ(stayed.lost, RenderNodeFrame::Lost::kNo);
  ASSERT_TRUE(stayed.figures.has_value());
  EXPECT_EQ(stayed.figures->frame, 0U);
}

}  // namespace
}  // namespace umbra::coordinator
