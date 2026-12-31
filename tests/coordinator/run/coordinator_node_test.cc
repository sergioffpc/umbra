// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests a whole distributed render, with its two sides in one process:
//
// - The coordinator node (include/umbra/coordinator/run/coordinator_node.h)
//   reads the render settings, hands out the sample passes and folds the
//   partial films that come back.
// - A render node (include/umbra/network/service/render_node.h) opens the same
//   stage through the render delegate. It renders the passes it is handed on a
//   CPU device, and sends back its partial films.
//
// The two sides talk over an InMemoryNetwork, a network in the process's memory
// (tests/network/transport/in_memory_transport.h).
//
// Why the images show that the fold is right. A pass gives the same samples on
// any device. A film holds the mean of its passes, and folds weighted by the
// samples it counts. So the images that the coordinator node writes must equal
// those of a local render of the same stage, up to rounding. The tests compare
// them float by float.
//
// Why the images are not enough. An image with one pass folded twice, or one
// pass lost, still looks right. So the tests also check that each pass of each
// product folds exactly once.
//
// Why the speed of the machine changes nothing. On a loaded machine, a render
// node may be slow, and a coordinator node could take it for lost. So the tests
// replace the clocks:
//
// - The coordinator node's clock stands still, so it finds no render node
//   silent (StillClock). One test moves it by hand instead.
// - The render node's clock moves one second at each read (SteppedClock). So
//   the film interval T passes between two batches, and the render node sends
//   partial films while it renders. The image is then the fold of several
//   partial films, and not of one.
// - When several render nodes must all take part, they meet before any of them
//   renders a pass (Rendezvous).
//
// Some tests play the render node by hand instead. It renders nothing, and
// sends each message at a chosen moment. Those tests show when the coordinator
// node grants a partial film, and which render nodes it accepts, refuses or
// turns away.

#include "umbra/coordinator/run/coordinator_node.h"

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
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_waits.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/resume.h"
#include "umbra/coordinator/image/channels.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/image/film_color.h"
#include "umbra/coordinator/run/frame_report.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"
#include "umbra/render/frontend/session/session.h"
#include "umbra/shared/film/host_film.h"
#include "umbra/shared/metric/commit_figures.h"
#include "umbra/shared/metric/device_kind.h"
#include "umbra/shared/metric/frame_statistics.h"
#include "umbra/shared/pass/batch_log.h"
#include "umbra/shared/pass/image_tile_counter.h"
#include "umbra/shared/pass/product_passes.h"
#include "umbra/shared/prim/change_set.h"
#include "umbra/shared/product/frame_parameters.h"
#include "umbra/shared/product/image.h"
#include "umbra/shared/product/image_tiles.h"
#include "umbra/shared/product/render_product.h"
#include "umbra/shared/stage_digest/stage_digest.h"
#include "umbra/shared/stage_identity/stage_identity.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::quantity::PassCount;

using render::frontend::session::StageRender;
using scripted::BatchOf;
using scripted::CoordinatorNodeRun;
using scripted::FakeRenderNode;
using scripted::ProductFrameOf;

// A stage of two render products, each with its own samples per pixel. The
// beauty holds the color, in 6 passes. The aux holds the depth and the normal,
// in 3 passes. Every channel is a float, so the files hold the floats as
// rendered. A perspective camera sees a sphere lit by a distant light. The
// samples of a pixel differ, above all at the sphere's edges, so a lost pass
// changes the image.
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

// A clock that moves one second on at each read. So whatever the render node
// times takes at least one second, however fast the machine is.
class SteppedClock {
 public:
  // This clock as a network::protocol::Clock. The SteppedClock outlives the
  // Clock.
  [[nodiscard]] network::protocol::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::seconds(steps_.fetch_add(1)));
    };
  }

 private:
  // The reads so far, which are the seconds since the clock's epoch.
  std::atomic<std::int64_t> steps_{0};
};

// The coordinator node's clock in most of these tests, which stands still.
//
// The coordinator node uses its clock to find a render node silent or a send
// stalled, both after kSilence. On a real clock, a loaded machine or a
// sanitizer's slowdown could make it lose a render node that is only slow. On a
// clock that stands still, it loses none for time.
//
// Two more things follow. The coordinator node measures no rate, so each zone
// is one pass per device. And no heartbeat of its own ever falls due.
// tests/coordinator/run/losses_test.cc moves a clock through the rules of time.
network::protocol::Clock StillClock() {
  return [] { return std::chrono::steady_clock::time_point{}; };
}

// The place where the render nodes of a test meet before any of them
// renders a pass. Each render node that arrives waits until all `count`
// have arrived. So every render node joins the run before the first one can
// render every pass and end the run, however late the others load the
// stage.
class Rendezvous {
 public:
  // A meeting of `count` render nodes.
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
  // Guards waiting_.
  std::mutex mutex_;
  // Notified once every render node has arrived.
  std::condition_variable all_;
  // The render nodes yet to arrive.
  int waiting_;
};

// The lock that a render node of a test holds while it works in OpenUSD: as it
// opens the stage, syncs a frame and closes the stage. Outside the tests, a
// render node runs alone in its process. Two of them in one process would work
// in OpenUSD at once. OpenUSD guards the data they share, but inside libraries
// that ThreadSanitizer does not see into. So it would report races that
// OpenUSD's guards prevent. The devices still commit and render side by side.
std::mutex& OpenUsdWork() {
  static std::mutex work;
  return work;
}

// The stage a render node opens through the render delegate, on the render
// node's devices. The coordinator node hands out the passes of its products.
// The devices see no frame until the render node commits it.
class SessionStage final : public network::service::NodeStage {
 public:
  // The stage of `session`. Its first commit waits at `meeting`, unless
  // `meeting` is null.
  SessionStage(std::unique_ptr<render::frontend::session::Session> session,
               Rendezvous* meeting)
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

  std::expected<shared::stage_identity::StageIdentity, base::core::Error>
  Identity() const override {
    return session_->Layers().and_then(
        [](const std::vector<shared::stage_identity::LayerSource>& layers) {
          return shared::stage_digest::IdentityOf(layers);
        });
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code) override {
    const std::scoped_lock lock(OpenUsdWork());
    if (auto started = session_->StartFrame(number, time_code); !started) {
      return std::unexpected(started.error());
    }
    std::vector<std::string> paths;
    for (const shared::product::RenderProduct& product :
         session_->synced().products) {
      paths.push_back(product.path);
    }
    return paths;
  }

  std::vector<network::protocol::ProductView> Views() const override {
    std::vector<network::protocol::ProductView> views;
    for (const shared::product::RenderProduct& product :
         session_->synced().products) {
      views.push_back({
          .world_to_camera = product.world_to_camera,
          .world_to_ndc = product.world_to_ndc,
          .file_pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      });
    }
    return views;
  }

  std::expected<std::vector<network::protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    // The render node commits a frame once the coordinator node announces it.
    // That is after the render node joins, and before it asks for a pass.
    if (meeting_ != nullptr) {
      std::exchange(meeting_, nullptr)->Arrive();
    }
    const auto committed = session_->CommitFrame();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
    std::vector<network::protocol::DeviceCommit> devices;
    for (const shared::metric::DeviceCommitStatistics& device :
         committed->by_device) {
      devices.push_back({
          .fit = device.fit == shared::metric::CommitFit::kFits
                     ? network::protocol::DeviceFit::kFits
                     : network::protocol::DeviceFit::kSatOut,
          .held_bytes = device.figures.held_bytes,
          .held_by_kind = device.figures.held_by_kind,
      });
    }
    return devices;
  }

  shared::metric::HeldByKind HostCopies() const override {
    return shared::metric::KindsOf(session_->synced_host_copies());
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    return session_->FinishFrame();
  }

  shared::metric::FrameStatistics FrameFigures() const override {
    return session_->statistics();
  }

  shared::metric::LoadStatistics LoadFigures() const override {
    return session_->load_statistics();
  }

 private:
  // The session that renders the stage.
  std::unique_ptr<render::frontend::session::Session> session_;
  // Where the first commit waits for the other render nodes. It is null once
  // the commit has waited, or when the commit waits for none.
  Rendezvous* meeting_;
};

// A real render node that serves one run of the coordinator node of `network`.
// It runs on a thread of its own until the run ends:
// - `host` names its machine.
// - `devices` are its devices, by default one CPU device, cpu0.
// - `clock` times its load, its film interval and its heartbeats.
// - `directory` stands for the directory it runs in. It is only kept, and
//   nothing reads it.
// - It waits at `meeting`, if set, before its first commit.
// - It connects only once the run of `after`, if set, has ended.
// - `silence` is the clock by which it judges the coordinator node silent. By
//   default that clock stands still, as StillClock does.
// - `origin` says whether it is the coordinator node's own render node,
//   which learns the guiding fields.
class TestRenderNode {
 public:
  TestRenderNode(network::transport::InMemoryNetwork& network,
                 std::filesystem::path directory,
                 network::protocol::Clock clock,
                 std::vector<device::pipeline::Device*> devices = {},
                 std::string host = "render-01", Rendezvous* meeting = nullptr,
                 const TestRenderNode* after = nullptr,
                 network::protocol::Clock silence = StillClock(),
                 network::protocol::NodeOrigin origin =
                     network::protocol::NodeOrigin::kJoined)
      : host_(std::move(host)),
        origin_(origin),
        directory_(std::move(directory)),
        devices_(devices.empty()
                     ? std::vector<device::pipeline::Device*>{&device_}
                     : std::move(devices)),
        thread_([this, &network, clock = std::move(clock), meeting, after,
                 silence = std::move(silence)] {
          Serve(network, clock, meeting, after, silence);
          ended_.set_value();
        }) {}

  // Waits for the run to end. Returns how it ended for the render node.
  [[nodiscard]] network::service::RunEnd Join() {
    thread_.join();
    return end_;
  }

  // Waits for the run to end. Unlike Join, any thread may call it, and any
  // number of times.
  void AwaitEnd() const { ended_future_.wait(); }

 private:
  // Serves the run, as the class comment says.
  void Serve(network::transport::InMemoryNetwork& network,
             const network::protocol::Clock& clock, Rendezvous* meeting,
             const TestRenderNode* after,
             const network::protocol::Clock& silence) {
    if (after != nullptr) {
      after->AwaitEnd();
    }
    auto link = network.Connect(network::transport::Endpoint{},
                                base::identity::HostName(host_));
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return;
    }
    network::service::RenderNode node{.devices = {}, .origin = origin_};
    for (const device::pipeline::Device* const device : devices_) {
      node.devices.push_back({.name = std::string(device->name()),
                              .kind = shared::metric::DeviceKind::kCpu,
                              .memory_bytes = base::quantity::Bytes()});
    }
    end_ = network::service::ServeRun(
        *link, node,
        [this, meeting](const network::protocol::RunMessage& run,
                        shared::pass::ProductPasses& passes)
            -> std::expected<std::unique_ptr<network::service::NodeStage>,
                             base::core::Error> {
          const std::scoped_lock lock(OpenUsdWork());
          auto session = render::frontend::session::OpenSession(
              run.scene,
              {
                  .settings = run.settings,
                  .passes = &passes,
                  .image_tile_order = run.image_tile_order,
              },
              devices_);
          if (!session.has_value()) {
            return std::unexpected(session.error());
          }
          return std::make_unique<SessionStage>(std::move(*session), meeting);
        },
        clock, {}, silence);
  }

  // The name of the render node's machine.
  std::string host_;
  // Whether it is the coordinator node's own render node.
  network::protocol::NodeOrigin origin_;
  // The directory that stands for the one the render node runs in.
  std::filesystem::path directory_;
  // The device of a render node that is given none.
  device::cpu::CpuDevice device_{base::identity::NumaNode{0}};
  // The devices the render node renders on.
  std::vector<device::pipeline::Device*> devices_;
  // How the run ended. Read once the thread has joined.
  network::service::RunEnd end_ =
      network::service::RunEnd::kCoordinatorNodeLost;
  // Set once the run has ended; see AwaitEnd().
  std::promise<void> ended_;
  // The future of ended_, which any thread may wait on.
  std::shared_future<void> ended_future_ = ended_.get_future().share();
  std::thread thread_;
};

// The floats of the render var `var` in `part`, which is read back from a
// product's file. The var has `channels` channels of `source`. The floats come
// pixel after pixel, with the channels of a pixel together, in the order a
// render buffer holds them.
std::vector<float> VarOf(const base::bridge::oiio::ExrReadPart& part,
                         std::string_view var,
                         shared::product::RenderVarSource source,
                         std::uint32_t channels) {
  std::vector<std::size_t> columns;
  for (const std::string_view name :
       image::ChannelNames(source, base::quantity::ChannelCount(channels))) {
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
std::vector<float> FloatsOf(const base::bridge::oiio::ExrReadPart& part,
                            std::string_view name) {
  for (const base::bridge::oiio::ExrReadAttribute& attribute :
       part.attributes) {
    if (attribute.name == name &&
        std::holds_alternative<std::vector<float>>(attribute.value)) {
      return std::get<std::vector<float>>(attribute.value);
    }
  }
  return {};
}

// The pixels of the color film `film` as a file shows them, four floats each.
// The film holds light as XYZ and an alpha. The file holds the same light as
// ACEScg (include/umbra/base/colorimetry/colorimetry.h).
std::vector<float> ShownOf(std::span<const float> film) {
  std::vector<float> shown(film.size());
  image::ShowPlane(shared::product::FilmValue::kXyz, film, shown);
  return shown;
}

// The floats of `projection`'s matrix, row after row, as a file records it.
std::vector<float> FloatsOf(
    const base::math::Projectiond<base::math::World>& projection) {
  const auto numbers = base::math::RowMajor<float>(projection);
  return {numbers.begin(), numbers.end()};
}

// The floats of `transform`'s matrix, row after row, as a file records it.
std::vector<float> FloatsOf(
    const base::math::Transformd<base::math::World, base::math::Camera>&
        transform) {
  const auto numbers = base::math::RowMajor<float>(transform);
  return {numbers.begin(), numbers.end()};
}

// Expects `written` to equal `local` up to the rounding of the fold: a
// hundred-thousandth of the value, or of 1 for a smaller value. Also expects
// `local` to vary from pixel to pixel. An image of one color everywhere would
// match many wrong renders.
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

// The files of a run with one render node hold the images of a local render of
// the same stage. The beauty's file also records how the camera saw the frame,
// and which red, green, blue and white its colors are made of: those of ACEScg.
TEST_F(CoordinatorNodeTest, OneRenderNodeRendersTheImagesOfALocalRender) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  ASSERT_TRUE((*local)->RenderFrame().has_value());
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const auto beauty =
      base::bridge::oiio::ReadMultipartExr((out / "beauty.exr").string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(VarOf(beauty->at(0), "color",
                        shared::product::RenderVarSource::kColor, 4),
                  ShownOf((*local)->Pixels("color", 0)), "color");
  const shared::product::RenderProduct& seen =
      (*local)->settings().products.at(0);
  EXPECT_EQ(FloatsOf(beauty->at(0), "worldToCamera"),
            FloatsOf(seen.world_to_camera));
  EXPECT_EQ(FloatsOf(beauty->at(0), "worldToNDC"), FloatsOf(seen.world_to_ndc));
  // The x and y of ACEScg's red, green, blue and white, in that order.
  EXPECT_EQ(FloatsOf(beauty->at(0), "chromaticities"),
            (std::vector{0.713F, 0.293F, 0.165F, 0.830F, 0.128F, 0.044F,
                         0.32168F, 0.33767F}));
  const auto aux =
      base::bridge::oiio::ReadMultipartExr((out / "aux.exr").string());
  ASSERT_TRUE(aux.has_value()) << aux.error().message();
  ExpectSameImage(
      VarOf(aux->at(0), "depth", shared::product::RenderVarSource::kDepth, 1),
      (*local)->Pixels("depth", 1), "depth");
  ExpectSameImage(
      VarOf(aux->at(0), "normal", shared::product::RenderVarSource::kNormal, 3),
      (*local)->Pixels("normal", 1), "normal");
}

// The coordinator node folds every pass of every product frame exactly once.
// Two frames of two products give four product frames. Each has 6 passes of the
// beauty, or 3 of the aux. The sum of the passes folded shows that none folded
// twice, and their ranges show that none is missing.
TEST_F(CoordinatorNodeTest, FoldsEveryPassOfEveryProductFrameOnce) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(
      network,
      {
          .scene = (*local)->scene().string(),
          .settings = {},
          .idle_gpus = {},
          .directory = out.string(),
          .time_codes = {std::nullopt, base::quantity::TimeCode(1.0)},
          .display = nullptr,
          .writing = {},
          .frame_ended = {},
      },
      StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->products.size(), 4U);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded.Value(), samples) << product.file;
    EXPECT_EQ(scripted::OneZone(product.folded), PassCount(samples))
        << product.file;
  }
}

// A render node prepares no product file. The coordinator node alone creates
// the directory of a product's file, under the directory of the run's products.
// In this stage, the beauty's file is in a directory of its own. After the run,
// the file is there.
//
// A render node is given no directory for the products. It reads the file's
// path from the stage, where the path is relative. If it prepared the file, the
// directory would appear under the working directory of its process, which here
// is the test's. The directory's name holds the process's number, so no other
// test creates it.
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

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_TRUE(std::filesystem::exists(out / directory / "beauty.exr"));
  EXPECT_FALSE(
      std::filesystem::exists(std::filesystem::current_path() / directory));
}

// Renders `stage` with one render node, and returns the report of its one
// frame's products.
std::vector<ProductReport> ProductsOfOneFrame(std::string_view stage) {
  auto local = StageRender::Open(stage);
  EXPECT_TRUE(local.has_value()) << local.error().message();
  if (!local.has_value()) {
    return {};
  }
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  EXPECT_TRUE(figures.has_value()) << figures.error().message();
  if (!figures.has_value() || figures->frames.size() != 1) {
    ADD_FAILURE() << "the run has no one frame";
    return {};
  }
  return figures->frames.front().products;
}

// The report of a frame counts the pixels of each product's color that hold
// light, and measures its mean luminance. The lit ball covers part of the
// beauty's 24 × 16 pixels, and the background around it is black. The aux has
// no color, so it has neither figure.
TEST_F(CoordinatorNodeTest, TheReportMeasuresTheColorOfEachProduct) {
  const std::vector<ProductReport> products = ProductsOfOneFrame(kStage);
  ASSERT_EQ(products.size(), 2U);
  const ProductReport& beauty = products.front();
  ASSERT_TRUE(beauty.lit_pixels.has_value());
  EXPECT_GT(*beauty.lit_pixels, base::quantity::PixelCount(0));
  EXPECT_LT(*beauty.lit_pixels, beauty.pixels);
  ASSERT_TRUE(beauty.mean_luminance.has_value());
  EXPECT_GT(*beauty.mean_luminance, 0.0);
  EXPECT_FALSE(products.back().lit_pixels.has_value());
  EXPECT_FALSE(products.back().mean_luminance.has_value());
}

// A stage with no light renders a black color, whose count and mean luminance
// are 0.
TEST_F(CoordinatorNodeTest, AStageWithNoLightCountsNoPixelThatHoldsLight) {
  std::string stage(kStage);
  const std::size_t sun = stage.find("    def DistantLight \"sun\"");
  ASSERT_NE(sun, std::string::npos);
  const std::size_t end =
      stage.find("    }\n", sun) + std::string_view("    }\n").size();
  stage.erase(sun, end - sun);
  const std::vector<ProductReport> products = ProductsOfOneFrame(stage);
  ASSERT_EQ(products.size(), 2U);
  EXPECT_EQ(products.front().lit_pixels, base::quantity::PixelCount(0));
  EXPECT_EQ(products.front().mean_luminance, 0.0);
}

// kStage with a ball that moves from frame 1 to frame 3. Each file's name holds
// its frame's number, so each frame writes files of its own.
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

// Renders frame `frame` of MovingStage with `local`, with the samples that a
// run takes. A frame's samples depend on its number in the run. A run of the
// frames from 1 on numbers them from 0, so frame 1 is number 0.
std::expected<void, base::core::Error> RenderAsInRun(StageRender& local,
                                                     int frame) {
  return local.RenderFrame(base::quantity::TimeCode(frame),
                           static_cast<std::uint32_t>(frame - 1));
}

// Expects the files of frame `frame`, which the coordinator node wrote in
// `out`, to hold the images of `local`, a local render of the same frame. It
// compares the beauty's color and the aux's depth.
void ExpectFrameOf(const std::filesystem::path& out, int frame,
                   const StageRender& local) {
  const std::string number = std::format("{:04}", frame);
  const auto beauty = base::bridge::oiio::ReadMultipartExr(
      (out / std::format("beauty.{}.exr", number)).string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(VarOf(beauty->at(0), "color",
                        shared::product::RenderVarSource::kColor, 4),
                  ShownOf(local.Pixels("color", 0)),
                  std::format("color of frame {}", frame));
  const auto aux = base::bridge::oiio::ReadMultipartExr(
      (out / std::format("aux.{}.exr", number)).string());
  ASSERT_TRUE(aux.has_value()) << aux.error().message();
  ExpectSameImage(
      VarOf(aux->at(0), "depth", shared::product::RenderVarSource::kDepth, 1),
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

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0),
                                    base::quantity::TimeCode(3.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 6U);
  ASSERT_EQ(figures->render_nodes.size(), 1U);
  EXPECT_EQ(figures->render_nodes.front().commits.size(), 3U);

  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// Each frame's report carries the render node's own figures of that frame. The
// figures of frame N are:
// - the sync of N, which runs while frame N−1 renders;
// - the commit of N;
// - the render of N;
// - the load of the stage, with the first frame alone.
//
// The first frame syncs every prim, and the second syncs only the ball that
// moved. So the sync of each frame must land in its own report, or the counts
// of prims would be wrong. The coordinator node also calls frame_ended once per
// frame, in order.
TEST_F(CoordinatorNodeTest, TheFiguresOfAFrameCarryItsSyncCommitAndRender) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  std::vector<std::uint32_t> ended;
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended =
                         [&ended](const FrameReport& report) {
                           ended.push_back(report.frame.Value());
                         },
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(ended, (std::vector<std::uint32_t>{0, 1}));
  ASSERT_EQ(figures->frames.size(), 2U);

  std::vector<shared::metric::PrimCount> synced;
  for (const FrameReport& report : figures->frames) {
    ASSERT_EQ(report.render_nodes.size(), 1U);
    const RenderNodeFrame& part = report.render_nodes.front();
    EXPECT_EQ(part.host, base::identity::HostName("render-01"));
    EXPECT_EQ(part.lost, RenderNodeFrame::Lost::kNo);
    ASSERT_TRUE(part.figures.has_value()) << "frame " << report.frame.Value();
    const network::protocol::RenderNodeFigures& own = *part.figures;
    EXPECT_EQ(own.frame, report.frame);
    EXPECT_EQ(own.load.has_value(), report.frame.Value() == 0);
    synced.push_back(own.sync.prims);
    EXPECT_GT(own.commit, shared::metric::PhaseTime(0.0));
    ASSERT_EQ(own.devices.size(), 1U);
    const network::protocol::DeviceFigures& cpu = own.devices.front();
    EXPECT_EQ(cpu.name, "cpu0");
    EXPECT_EQ(cpu.fit, shared::metric::CommitFit::kFits);
    EXPECT_GT(cpu.commit.held_bytes, base::quantity::Bytes());
    // The render node's one device renders every pass of each product: 6
    // of the beauty and 3 of the aux. The coordinator node folds them all from
    // the render node's films.
    ASSERT_EQ(cpu.products.size(), 2U);
    EXPECT_EQ(cpu.products.at(0).passes.Value(), 6U);
    EXPECT_EQ(cpu.products.at(1).passes.Value(), 3U);
    EXPECT_EQ(part.measures.passes.Value(), 9U);
    EXPECT_GT(part.measures.received_bytes, base::quantity::Bytes());
    EXPECT_GT(own.peak_rss_bytes, base::quantity::Bytes());
    ASSERT_EQ(report.products.size(), 2U);
    EXPECT_EQ(report.products.at(0).samples_per_pixel.Value(), 6U);
    EXPECT_EQ(report.products.at(0).write.files,
              shared::metric::WrittenFileCount(1));
    EXPECT_GT(report.products.at(0).write.bytes, base::quantity::Bytes());
  }
  ASSERT_EQ(synced.size(), 2U);
  EXPECT_GT(synced.at(0), synced.at(1));
  EXPECT_GT(synced.at(1), shared::metric::PrimCount());
}

// A CPU device that runs out of memory at its commit number `runs_out`, counted
// from 0. That commit fails with kResourceExhausted, as on a device whose
// memory fills halfway through. The device counts the products it renders after
// each commit, so a test sees whether it rendered again.
class TightDevice final : public device::pipeline::Device {
 public:
  // A device whose commit number `runs_out` fails.
  explicit TightDevice(std::uint32_t runs_out) : runs_out_(runs_out) {}

  [[nodiscard]] std::string_view name() const override { return "cpu1"; }

  std::expected<void, base::core::Error> Commit(
      const shared::prim::ChangeSet& changes) override {
    const bool runs_out = renders_.size() == runs_out_;
    renders_.push_back(0);
    if (runs_out) {
      using enum shared::metric::MemoryKind;
      full_ = shared::metric::CommitFigures();
      full_->held_by_kind.at(kTextures) = kMiB * 3U;
      full_->held_by_kind.at(kPoints) = kMiB;
      full_->held_bytes = full_->held_by_kind.total();
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kResourceExhausted, "the frame does not fit"));
    }
    return inner_.Commit(changes);
  }

  // Once the device has run out of memory, what it held as it did: textures
  // 3 MiB and points 1 MiB.
  [[nodiscard]] shared::metric::CommitFigures last_commit() const override {
    return full_.value_or(inner_.last_commit());
  }

  std::expected<void, base::core::Error> Render(
      const shared::product::FrameParameters& frame,
      shared::pass::ImageTileCounter& passes, shared::film::HostFilm& film,
      shared::pass::BatchLog& batches) override {
    ++renders_.back();
    return inner_.Render(frame, passes, film, batches);
  }

  // The number of products the device rendered after each commit, in the order
  // of the commits. The device has one entry per change set it was given.
  [[nodiscard]] const std::vector<int>& renders() const { return renders_; }

 private:
  static constexpr base::quantity::Bytes kMiB{std::uint64_t{1} << 20U};
  device::cpu::CpuDevice inner_{base::identity::NumaNode{0}};
  // The number of the commit that fails, counted from 0.
  std::uint32_t runs_out_;
  // See last_commit(). None until the device runs out of memory.
  std::optional<shared::metric::CommitFigures> full_;
  // See renders().
  std::vector<int> renders_;
};

// A device that runs out of memory during a commit sits out the rest of the
// run. It holds a part of that frame's render data, and the delegate keeps no
// host copy to give it the rest. So it gets no change set and no pass again.
// The render node's other device renders every frame, and the images are right.
TEST_F(CoordinatorNodeTest, ADeviceThatRunsOutOfMemorySitsOutTheRestOfTheRun) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  device::cpu::CpuDevice first(base::identity::NumaNode{0});
  TightDevice tight(1);
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock(),
                      {&first, &tight});
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0),
                                    base::quantity::TimeCode(3.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // cpu1 runs out of memory at the second frame. It sits out the second and
  // the third frames: it gets no third change set, and renders no pass of
  // either frame.
  const std::vector<network::protocol::CommittedFrame>& commits =
      figures->render_nodes.front().commits;
  ASSERT_EQ(commits.size(), 3U);
  for (std::size_t frame = 0; frame < commits.size(); ++frame) {
    ASSERT_EQ(commits.at(frame).devices.size(), 2U);
    EXPECT_EQ(commits.at(frame).devices.at(0).fit,
              network::protocol::DeviceFit::kFits);
    EXPECT_EQ(commits.at(frame).devices.at(1).fit,
              frame == 0 ? network::protocol::DeviceFit::kFits
                         : network::protocol::DeviceFit::kSatOut);
  }
  ASSERT_EQ(tight.renders().size(), 2U);
  EXPECT_EQ(tight.renders().at(1), 0);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded.Value(), samples) << product.file;
  }
  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// A frame whose render data fits no device of any render node fails the run,
// with an error that names the frame. A render node asks for passes only for
// its devices that fit. So here nobody asks, and the run would wait forever for
// its passes. The coordinator node knows which devices fit, since each render
// node says so as it commits the frame. So it fails the run instead.
//
// Both render nodes meet before their first commit, so both take part in the
// first frame. Each runs out of memory at the second. The first frame fits, and
// is written. The error says what each device held as it ran out, and the bytes
// of the frame's changes, so that the user knows what to cut.
TEST_F(CoordinatorNodeTest, AFrameThatFitsNoDeviceOfAnyRenderNodeFailsTheRun) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TightDevice first(1);
  TightDevice second(1);
  Rendezvous meeting(2);
  TestRenderNode one(network, (*local)->directory() / "one", clock.AsClock(),
                     {&first}, "render-01", &meeting);
  TestRenderNode two(network, (*local)->directory() / "two", clock.AsClock(),
                     {&second}, "render-02", &meeting);
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0),
                                    base::quantity::TimeCode(3.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  EXPECT_NE(one.Join(), network::service::RunEnd::kRunEnded);
  EXPECT_NE(two.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kResourceExhausted);
  EXPECT_TRUE(figures.error().message().contains("frame 2 fits no device"))
      << figures.error().message();
  // The error says what filled each device's memory, and what the frame's
  // changes hold: the sphere that moves syncs again, so they are not 0.
  for (const std::string_view host : {"render-01", "render-02"}) {
    EXPECT_TRUE(figures.error().message().contains(std::format(
        "cpu1 of {} held 4 MiB: textures 3 MiB, points 1 MiB", host)))
        << figures.error().message();
  }
  EXPECT_TRUE(figures.error().message().contains("the frame's changes hold "))
      << figures.error().message();
  EXPECT_FALSE(
      figures.error().message().contains("the frame's changes hold 0 B"))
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

// The run's figures name the render node that joined, its host and its devices,
// and the time it took to load the stage.
TEST_F(CoordinatorNodeTest, KnowsTheRenderNodeThatJoinedAndItsLoad) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                  },
                                  StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->render_nodes.size(), 1U);
  const RenderNodeRun& joined = figures->render_nodes.front();
  EXPECT_EQ(joined.number, base::identity::RenderNodeId{1});
  EXPECT_EQ(joined.host, base::identity::HostName("render-01"));
  ASSERT_EQ(joined.devices.size(), 1U);
  EXPECT_EQ(joined.devices.front().name, "cpu0");
  // The clock steps at least once between the two reads that time the load.
  // The heartbeat, which beats while the stage opens, may read it between
  // them too.
  EXPECT_GE(joined.load_time, std::chrono::seconds(1));
}

// The coordinator node reserves, for each product, the memory of two films of
// that product's largest frame. The product film has two buffers
// (include/umbra/shared/film/product_film.h). In this run, the second frame
// is larger than the first. So a size taken from the first frame would be too
// small.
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

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // Two films of 32 × 20 pixels of float32 per product. A pixel holds its
  // count, then 4 channels: the beauty's color, or the aux's depth and
  // normal.
  constexpr base::quantity::Bytes kLargest =
      base::quantity::BytesOf<float>(32 * 20 * (1 + 4));
  EXPECT_EQ(figures->film_bytes,
            (std::vector<base::quantity::Bytes>{2U * kLargest, 2U * kLargest}));
}

// The payload of the next message on `connection`, which must be of `kind`.
// Waits for it up to 10 s, and skips the coordinator node's heartbeats.
std::vector<std::byte> Expect(network::transport::Connection& connection,
                              network::transport::MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (!received.has_value() ||
        received->status == network::transport::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << network::transport::MessageKindName(kind);
      return {};
    }
    if (received->status == network::transport::ReceiveStatus::kMessage &&
        received->kind != network::transport::MessageKind::kHeartbeat) {
      EXPECT_EQ(received->kind, kind)
          << network::transport::MessageKindName(received->kind);
      return {received->payload.begin(), received->payload.end()};
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  ADD_FAILURE() << "no " << network::transport::MessageKindName(kind);
  return {};
}

// Whether `connection` receives no message for 300 ms. The coordinator node's
// heartbeats do not count.
bool StaysQuiet(network::transport::Connection& connection) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(0));
    if (received.has_value() &&
        received->status == network::transport::ReceiveStatus::kMessage &&
        received->kind == network::transport::MessageKind::kHeartbeat) {
      continue;
    }
    if (!received.has_value() ||
        received->status != network::transport::ReceiveStatus::kTimedOut) {
      ADD_FAILURE() << (received.has_value() &&
                                received->status ==
                                    network::transport::ReceiveStatus::kMessage
                            ? network::transport::MessageKindName(
                                  received->kind)
                            : "closed");
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

// Sends `floats` floats of 0.5 on `connection`, split into `chunks`
// kFilmChunk messages of product frame `product`.
void SendChunks(network::transport::Connection& connection,
                network::protocol::ProductFrame product, std::size_t floats,
                std::size_t chunks) {
  const std::vector<float> means(floats, 0.5F);
  const std::span<const float> all(means);
  const std::size_t each = (floats + chunks - 1) / chunks;
  // The chunk names its product frame by two 32-bit numbers.
  const std::uint32_t frame = product.frame.Value();
  const std::uint32_t index = product.product.Value();
  for (std::size_t first = 0; first < floats; first += each) {
    const auto part = all.subspan(first, std::min(each, floats - first));
    std::vector<std::span<const std::byte>> parts{
        std::as_bytes(std::span(&frame, 1)),
        std::as_bytes(std::span(&index, 1)),
        std::as_bytes(part),
    };
    ASSERT_TRUE(
        connection.SendParts(network::transport::MessageKind::kFilmChunk, parts)
            .has_value());
  }
}

// The whole image of kStage, the image tiles of each of its zones: its 24 × 16
// pixels are 2 × 1 image tiles of 16 × 16.
constexpr shared::product::Zone kImage{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(2),
};

// Sends on `connection` the header of a film of `product`. The film holds
// the passes of `passes` in kImage, in `floats` floats.
void SendHead(network::transport::Connection& connection,
              network::protocol::ProductFrame product,
              shared::film::PassBatch passes, std::uint64_t floats) {
  const std::uint64_t zones = 1;
  std::vector<std::uint32_t> words{product.frame.Value(),
                                   product.product.Value()};
  const std::array<std::uint32_t, 2> zone{kImage.first.Value(),
                                          kImage.end.Value()};
  const auto count = static_cast<std::uint64_t>(passes.size().Value());
  std::vector<std::span<const std::byte>> parts{
      std::as_bytes(std::span(words)),      std::as_bytes(std::span(&zones, 1)),
      std::as_bytes(std::span(zone)),       std::as_bytes(std::span(&count, 1)),
      std::as_bytes(std::span(&floats, 1)),
  };
  ASSERT_TRUE(
      connection.SendParts(network::transport::MessageKind::kFilmHeader, parts)
          .has_value());
}

// Asks on `connection` for zones of `product`'s frame until they hold `passes`
// passes. Each zone must be of `product`. The coordinator node accepts a
// partial film only when its render node holds the passes in it, so the test
// takes them first.
//
// A render node played by hand may ask before it has committed the frame. The
// coordinator node tells such a render node of an ended product a second time,
// with an empty zone at its next request. The function reads past such a
// zone.
void TakePasses(network::transport::Connection& connection,
                network::protocol::ProductFrame product, std::uint32_t passes) {
  std::uint32_t held = 0;
  while (held < passes) {
    ASSERT_TRUE(
        network::protocol::Send(
            connection, network::protocol::ZoneRequest{.frame = product.frame})
            .has_value());
    auto taken = network::protocol::ReadHandedZone(
        Expect(connection, network::transport::MessageKind::kZone));
    while (taken.has_value() && taken->passes.IsEmpty() &&
           taken->product != product) {
      taken = network::protocol::ReadHandedZone(
          Expect(connection, network::transport::MessageKind::kZone));
    }
    ASSERT_TRUE(taken.has_value());
    ASSERT_EQ(taken->product, product);
    ASSERT_FALSE(taken->passes.IsEmpty());
    EXPECT_EQ(taken->zone, kImage);
    held += taken->passes.size().Value();
  }
}

// The coordinator node grants a second partial film of a product frame only
// once the first has folded. The render node played by hand says that a second
// one is ready while it still sends the first. The grant comes only after the
// first one's last chunk.
TEST_F(CoordinatorNodeTest,
       GrantsASecondFilmOfAProductFrameOnlyOnceTheFirstFolds) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .kind = shared::metric::DeviceKind::kCpu,
                             .idle_gpus = {},
                             .directory = out.string(),
                             .time_codes = {std::nullopt},
                             .display = nullptr,
                             .writing = {},
                             .frame_ended = {},
                         },
                         StillClock());
  });
  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("scripted"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;

  // The render node joins with one device and commits the frame. It then takes
  // the beauty's one zone, its whole image with all six passes. It takes the
  // aux's passes later.
  Expect(connection, network::transport::MessageKind::kRun);
  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = shared::metric::DeviceKind::kCpu,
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
  ASSERT_TRUE(
      network::protocol::Send(connection,
                              network::protocol::ZoneRequest{
                                  .frame = base::quantity::FrameIndex(0)})
          .has_value());
  const auto taken = network::protocol::ReadHandedZone(
      Expect(connection, network::transport::MessageKind::kZone));
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(taken->zone, kImage);
  EXPECT_EQ(taken->passes.size().Value(), 6U);

  // The render node sends half of the beauty's first partial film, then says
  // that a second is ready. The second one's grant waits until the first has
  // folded. A partial film of 24 × 16 pixels holds each pixel's count, then its
  // 4 channels.
  constexpr std::uint64_t kFloats = 24 * 16 * (1 + 4);
  const network::protocol::ProductFrame beauty = ProductFrameOf(0, 0);
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = beauty})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  SendHead(connection, beauty, {BatchOf(0, 3)}, kFloats);
  SendChunks(connection, beauty, kFloats / 2, 1);
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = beauty})
                  .has_value());
  EXPECT_TRUE(StaysQuiet(connection));
  SendChunks(connection, beauty, kFloats / 2, 2);
  const auto granted = network::protocol::ReadFilmGrant(
      Expect(connection, network::transport::MessageKind::kFilmSend));
  ASSERT_TRUE(granted.has_value());
  EXPECT_EQ(granted->product, beauty);
  SendHead(connection, beauty, {BatchOf(3, 6)}, kFloats);
  SendChunks(connection, beauty, kFloats, 3);
  // Every pass of the beauty is folded. An empty zone says none is left.
  EXPECT_TRUE(network::protocol::ReadHandedZone(
                  Expect(connection, network::transport::MessageKind::kZone))
                  ->passes.IsEmpty());

  const network::protocol::ProductFrame aux = ProductFrameOf(0, 1);
  TakePasses(connection, aux, 3);
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = aux})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  SendHead(connection, aux, {BatchOf(0, 3)}, kFloats);
  SendChunks(connection, aux, kFloats, 1);
  Expect(connection, network::transport::MessageKind::kZone);
  Expect(connection, network::transport::MessageKind::kEnd);
  // The render node closes without sending figures. The coordinator node waits
  // for none.
  connection.Close();
  coordinating.join();

  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 2U);
  EXPECT_EQ(figures->products.at(0).films.Value(), 2U);
  EXPECT_EQ(scripted::OneZone(figures->products.at(0).folded), PassCount(6));
  EXPECT_EQ(figures->products.at(1).films.Value(), 1U);
}

// The coordinator node grants no partial film of a product while it still
// writes that product's frame before. The write reads the product film, so
// nothing may fold into it. The test holds the write of the first frame, and
// sees that the second frame's partial film waits. Once the test lets the write
// go on, the grant comes.
TEST_F(CoordinatorNodeTest,
       GrantsNoFilmOfAProductWhileTheFrameBeforeIsWritten) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  // The write of frame 0 waits until the test releases it.
  std::mutex mutex;
  std::condition_variable changed;
  bool writing = false;
  bool written = false;
  const FrameWriting hold = [&](base::quantity::FrameIndex frame) {
    if (frame != base::quantity::FrameIndex(0)) {
      return;
    }
    std::unique_lock lock(mutex);
    writing = true;
    changed.notify_all();
    changed.wait(lock, [&] { return written; });
  };
  network::transport::InMemoryNetwork network;
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .idle_gpus = {},
                             .directory = out.string(),
                             .time_codes = {base::quantity::TimeCode(1.0),
                                            base::quantity::TimeCode(2.0)},
                             .display = nullptr,
                             .writing = hold,
                             .frame_ended = {},
                         },
                         StillClock());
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
                                   .kind = shared::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::nullopt,
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  // A film of 24 × 16 pixels holds each pixel's count, then its 4 channels.
  constexpr std::uint64_t kFloats = 24 * 16 * (1 + 4);
  // The render node takes every pass of frame 0, and sends it whole, in
  // one film of each product.
  Expect(connection, network::transport::MessageKind::kFrame);
  for (const std::uint32_t product : {0U, 1U}) {
    const network::protocol::ProductFrame frame0 = ProductFrameOf(0, product);
    TakePasses(connection, frame0, product == 0 ? 6U : 3U);
    ASSERT_TRUE(network::protocol::Send(
                    connection, network::protocol::FilmReady{.product = frame0})
                    .has_value());
    Expect(connection, network::transport::MessageKind::kFilmSend);
    SendHead(connection, frame0, {BatchOf(0, product == 0 ? 6U : 3U)}, kFloats);
    SendChunks(connection, frame0, kFloats, 1);
    // The product frame is folded whole, so it has no pass left.
    Expect(connection, network::transport::MessageKind::kZone);
  }

  // The coordinator node announces frame 1 while the write of frame 0 is held.
  // The partial film of frame 1's beauty waits until that write ends.
  const auto announced = network::protocol::ReadFrame(
      Expect(connection, network::transport::MessageKind::kFrame));
  ASSERT_TRUE(announced.has_value());
  EXPECT_EQ(announced->frame.Value(), 1U);
  EXPECT_EQ(announced->products,
            (std::vector<std::string>{"/Render/beauty", "/Render/aux"}));
  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return writing; });
  }
  const network::protocol::ProductFrame beauty = ProductFrameOf(1, 0);
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = beauty})
                  .has_value());
  EXPECT_TRUE(StaysQuiet(connection));
  {
    const std::scoped_lock lock(mutex);
    written = true;
  }
  changed.notify_all();
  const auto granted = network::protocol::ReadFilmGrant(
      Expect(connection, network::transport::MessageKind::kFilmSend));
  ASSERT_TRUE(granted.has_value());
  EXPECT_EQ(granted->product, beauty);
  TakePasses(connection, beauty, 6);
  SendHead(connection, beauty, {BatchOf(0, 6)}, kFloats);
  SendChunks(connection, beauty, kFloats, 1);
  Expect(connection, network::transport::MessageKind::kZone);
  const network::protocol::ProductFrame aux = ProductFrameOf(1, 1);
  TakePasses(connection, aux, 3);
  ASSERT_TRUE(network::protocol::Send(
                  connection, network::protocol::FilmReady{.product = aux})
                  .has_value());
  Expect(connection, network::transport::MessageKind::kFilmSend);
  SendHead(connection, aux, {BatchOf(0, 3)}, kFloats);
  SendChunks(connection, aux, kFloats, 1);
  Expect(connection, network::transport::MessageKind::kZone);
  Expect(connection, network::transport::MessageKind::kEnd);
  // The render node closes without sending figures. The coordinator node waits
  // for none.
  connection.Close();
  coordinating.join();

  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->products.size(), 4U);
}

// Two render nodes in one run write the images of a local render of the same
// stage. Every pass folds once, whichever render node renders it.
TEST_F(CoordinatorNodeTest, TwoRenderNodesRenderTheImagesOfALocalRender) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  Rendezvous meeting(2);
  TestRenderNode first(network, (*local)->directory() / "first",
                       clock.AsClock(), {}, "render-01", &meeting);
  TestRenderNode second(network, (*local)->directory() / "second",
                        clock.AsClock(), {}, "render-02", &meeting);
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  EXPECT_EQ(first.Join(), network::service::RunEnd::kRunEnded);
  EXPECT_EQ(second.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  // Both render nodes join before either renders a pass. Which one renders
  // which pass depends on when each asks. tests/coordinator/run/zones_test.cc
  // checks that with render nodes played by hand.
  EXPECT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_TRUE(figures->turned_away.empty());
  ASSERT_EQ(figures->products.size(), 4U);
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded.Value(), samples) << product.file;
    EXPECT_EQ(scripted::OneZone(product.folded), PassCount(samples))
        << product.file;
  }
  for (const int frame : {1, 2}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// MovingStage with path guiding turned on, under a dome as well, so that
// light reaches the ball from every side and a bounce off it finds light: its
// learning phase trains a field.
std::string GuidedStage() {
  std::string stage = scripted::WithPathGuiding(MovingStage());
  const std::string_view sun = "    def DistantLight \"sun\"";
  stage.insert(stage.find(sun), R"(    def DomeLight "sky"
    {
        float inputs:intensity = 0.5
    }

)");
  return stage;
}

// Renders frame 1 of GuidedStage, guided, into `out`, with the own render
// node on `own` devices and `others` more render nodes, and shows it on
// `display`, if any. Returns how the frame was guided.
std::optional<GuidingOutcome> RenderGuided(
    const StageRender& local, const std::filesystem::path& out, std::size_t own,
    std::size_t others, image::Display* UMBRA_NULLABLE display = nullptr) {
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  Rendezvous meeting(static_cast<int>(1 + others));
  std::vector<std::unique_ptr<device::cpu::CpuDevice>> devices;
  std::vector<device::pipeline::Device*> owns;
  for (std::size_t index = 0; index < own; ++index) {
    owns.push_back(devices
                       .emplace_back(std::make_unique<device::cpu::CpuDevice>(
                           base::identity::NumaNode{0}))
                       .get());
  }
  TestRenderNode forked(network, out / "own", clock.AsClock(), owns,
                        "render-01", &meeting, nullptr, StillClock(),
                        network::protocol::NodeOrigin::kForked);
  std::vector<std::unique_ptr<TestRenderNode>> joined;
  for (std::size_t index = 0; index < others; ++index) {
    joined.push_back(std::make_unique<TestRenderNode>(
        network, out / std::format("node{}", index), clock.AsClock(),
        std::vector<device::pipeline::Device*>{},
        std::format("render-{:02}", index + 2), &meeting));
  }
  RunRequest request{
      .scene = local.scene().string(),
      .settings = {},
      .idle_gpus = {},
      .directory = out.string(),
      .time_codes = {base::quantity::TimeCode(1.0)},
      .display = display,
      .writing = {},
      .frame_ended = {},
  };
  request.own = OwnRenderNode::kForked;
  const auto figures = Coordinate(network, request, StillClock());
  EXPECT_EQ(forked.Join(), network::service::RunEnd::kRunEnded);
  for (const std::unique_ptr<TestRenderNode>& node : joined) {
    EXPECT_EQ(node->Join(), network::service::RunEnd::kRunEnded);
  }
  if (!figures.has_value() || figures->frames.size() != 1) {
    ADD_FAILURE() << (figures.has_value() ? "no frame"
                                          : figures.error().message());
    return std::nullopt;
  }
  return figures->frames.front().guiding.outcome;
}

// The color of the beauty of frame 1 that a run wrote into `out`.
std::vector<float> BeautyIn(const std::filesystem::path& out) {
  const auto beauty =
      base::bridge::oiio::ReadMultipartExr((out / "beauty.0001.exr").string());
  if (!beauty.has_value()) {
    ADD_FAILURE() << beauty.error().message();
    return {};
  }
  return VarOf(beauty->at(0), "color", shared::product::RenderVarSource::kColor,
               4);
}

// A guided frame renders the same image, up to float rounding, whatever the
// number of render nodes and of devices: the own render node's samples, and
// so the field, do not depend on how many devices trace them, and every
// render node renders each pass with the same field.
TEST_F(CoordinatorNodeTest,
       AGuidedFrameIsTheSameWhateverTheRenderNodesAndDevices) {
  auto local = StageRender::Open(GuidedStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path alone = (*local)->directory() / "alone";
  const std::filesystem::path many = (*local)->directory() / "many";

  EXPECT_EQ(RenderGuided(**local, alone, 1, 0), GuidingOutcome::kGuided);
  EXPECT_EQ(RenderGuided(**local, many, 2, 1), GuidingOutcome::kGuided);

  const std::vector<float> one = BeautyIn(alone);
  ASSERT_FALSE(one.empty());
  ExpectSameImage(BeautyIn(many), one, "guided color");
}

// A display that keeps every picture of the beauty's color, one per Update.
class BeautyDisplay final : public image::Display {
 public:
  void Begin(const shared::product::RenderProduct& product,
             std::span<const shared::product::RenderedVar> vars) override {
    vars_ = product.file.find("beauty") != std::string::npos
                ? vars
                : std::span<const shared::product::RenderedVar>();
  }
  void Update(const shared::product::PixelWindow& /*region*/) override {
    if (!vars_.empty()) {
      pictures.emplace_back(vars_.front().pixels.begin(),
                            vars_.front().pixels.end());
    }
  }
  void End() override { vars_ = {}; }

  // The beauty's color at each Update, in order: 4 floats a pixel, row by
  // row.
  std::vector<std::vector<float>> pictures;

 private:
  std::span<const shared::product::RenderedVar> vars_;
};

// A guided run with a display shows the small image of the learning phase
// first. The beauty is 24 × 16 pixels, and its small image 6 × 4: its first
// picture holds each pixel of the small image over a zone of 4 × 4 pixels,
// with light in it. The small image reaches no file: the run writes the image
// that a run without a display writes, up to float rounding.
TEST_F(CoordinatorNodeTest,
       AGuidedRunShowsTheSmallImageFirstAndWritesNoneOfIt) {
  auto local = StageRender::Open(GuidedStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path shown = (*local)->directory() / "shown";
  const std::filesystem::path hidden = (*local)->directory() / "hidden";
  BeautyDisplay display;

  EXPECT_EQ(RenderGuided(**local, shown, 1, 0, &display),
            GuidingOutcome::kGuided);
  EXPECT_EQ(RenderGuided(**local, hidden, 1, 0), GuidingOutcome::kGuided);

  ASSERT_GE(display.pictures.size(), 2U);
  const std::vector<float>& first = display.pictures.front();
  ASSERT_EQ(first.size(), 24U * 16U * 4U);
  for (std::size_t row = 0; row < 16; ++row) {
    for (std::size_t column = 0; column < 24; ++column) {
      const std::size_t pixel = (row * 24) + column;
      const std::size_t corner = ((row / 4 * 4) * 24) + (column / 4 * 4);
      for (std::size_t channel = 0; channel < 4; ++channel) {
        EXPECT_EQ(first.at((pixel * 4) + channel),
                  first.at((corner * 4) + channel))
            << row << ", " << column;
      }
    }
  }
  EXPECT_GT(first.at(1), 0.0F);
  const std::vector<float> written = BeautyIn(shown);
  ASSERT_FALSE(written.empty());
  ExpectSameImage(written, BeautyIn(hidden), "color with a display");
}

// A CPU device that asks the run to suspend in the middle of a frame. It asks
// as it starts the second product of the second frame it commits.
//
// The device chooses the moment, so the moment is the same on a fast machine
// and on a slow one. By then, the render node has rendered every pass of the
// first product. It renders the second only once the render node stops, which
// a run asked to suspend makes it do: the second product's zone holds every
// pass of it, and a device that rendered it at once could end the frame before
// the suspend comes. So the checkpoint holds a part of the frame.
//
// The coordinator node's side could not choose it as well. A partial film of
// the second frame folds only once the first frame is written. On a machine
// whose write is slow, the render node could render the whole second frame
// before that.
class SuspendingDevice final : public device::pipeline::Device {
 public:
  // Asks `control` to suspend. `control` outlives the device.
  explicit SuspendingDevice(checkpoint::RunControl& control)
      : control_(&control) {}

  [[nodiscard]] std::string_view name() const override { return inner_.name(); }

  std::expected<void, base::core::Error> Commit(
      const shared::prim::ChangeSet& changes) override {
    commits_.fetch_add(1);
    return inner_.Commit(changes);
  }

  [[nodiscard]] shared::metric::CommitFigures last_commit() const override {
    return inner_.last_commit();
  }

  std::expected<void, base::core::Error> Guide(
      const render::backend::guiding::FieldArrays* UMBRA_NULLABLE
          field) override {
    return inner_.Guide(field);
  }

  std::expected<std::vector<shared::pass::LightSample>, base::core::Error>
  Learn(const shared::product::FrameParameters& frame,
        const shared::film::PassBatch& passes, std::span<float> film) override {
    return inner_.Learn(frame, passes, film);
  }

  std::expected<void, base::core::Error> Render(
      const shared::product::FrameParameters& frame,
      shared::pass::ImageTileCounter& passes, shared::film::HostFilm& film,
      shared::pass::BatchLog& batches) override {
    // The second product, aux, is the one of 3 samples per pixel. The device
    // renders it once the render node stops, so the suspend comes before its
    // last pass, however fast the device is.
    if (commits_.load() == 2 &&
        frame.samples_per_pixel == base::quantity::SampleCount(3)) {
      control_->Request(checkpoint::RunStop::kSuspend);
      const auto until =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (!passes.IsStopping() && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    return inner_.Render(frame, passes, film, batches);
  }

 private:
  // The control of the run that the device asks to suspend.
  checkpoint::RunControl* control_;
  // The device that renders, cpu0.
  device::cpu::CpuDevice inner_{base::identity::NumaNode{0}};
  // The number of frames committed so far.
  std::atomic<int> commits_{0};
};

// The checkpoints of a run that starts as `start` says.
RunCheckpoints CheckpointsAt(RunStart start) {
  return {
      .interval = std::chrono::hours(1),
      .build = {.version = "test", .commit = "test"},
      .start = start,
  };
}

// A run suspended, then resumed with other render nodes, writes the images of a
// local render. One render node takes part in the first run, which suspends in
// the middle of its second frame. Two render nodes take part in the run that
// resumes it. That run renders only the second frame, and takes up the passes
// that the checkpoint holds. In the end, every pass of the frame has folded
// once.
TEST_F(CoordinatorNodeTest,
       ASuspendedRunResumedByOtherRenderNodesRendersTheSame) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  {
    network::transport::InMemoryNetwork network;
    SteppedClock clock;
    checkpoint::RunControl control;
    SuspendingDevice suspending(control);
    TestRenderNode node(network, (*local)->directory() / "node",
                        clock.AsClock(), {&suspending});
    const auto figures =
        Coordinate(network,
                   {
                       .scene = (*local)->scene().string(),
                       .settings = {},
                       .idle_gpus = {},
                       .directory = out.string(),
                       .time_codes = {base::quantity::TimeCode(1.0),
                                      base::quantity::TimeCode(2.0)},
                       .display = nullptr,
                       .writing = {},
                       .frame_ended = {},
                       .checkpoints = CheckpointsAt(RunStart::kNew),
                       .control = &control,
                   },
                   StillClock());
    EXPECT_EQ(node.Join(), network::service::RunEnd::kLeft);
    ASSERT_TRUE(figures.has_value()) << figures.error().message();
    EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
    // The first frame is written. The second frame is in the checkpoint,
    // with part of it rendered.
    ASSERT_EQ(figures->products.size(), 2U);
    const auto stored =
        checkpoint::ReadCheckpoint((out / "checkpoint.0002").string());
    ASSERT_TRUE(stored.has_value()) << stored.error().message();
    EXPECT_EQ(stored->frame.time_code, base::quantity::TimeCode(2.0));
    std::uint64_t held = 0;
    for (const checkpoint::CheckpointProduct& product :
         stored->frame.products) {
      held += checkpoint::LeastPassesOf(product).Value();
    }
    EXPECT_GT(held, 0U);
    EXPECT_LT(held, 6U + 3U);
  }

  // Before it renders, the resume says what the checkpoint holds of each
  // of the frame's two products.
  const auto stored =
      checkpoint::ReadCheckpoint((out / "checkpoint.0002").string());
  ASSERT_TRUE(stored.has_value()) << stored.error().message();
  ASSERT_EQ(stored->frame.products.size(), 2U);
  const checkpoint::CheckpointProduct& beauty = stored->frame.products.front();
  const checkpoint::CheckpointProduct& aux = stored->frame.products.back();
  const std::string resuming = std::format(
      "Resuming the run in '{}' from its checkpoint, at frame 2, which holds "
      "{} of the 6 passes of {}, {} of the 3 passes of {}",
      out.string(), checkpoint::LeastPassesOf(beauty).Value(), beauty.file,
      checkpoint::LeastPassesOf(aux).Value(), aux.file);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  Rendezvous meeting(2);
  TestRenderNode first(network, (*local)->directory() / "first",
                       clock.AsClock(), {}, "render-01", &meeting);
  TestRenderNode second(network, (*local)->directory() / "second",
                        clock.AsClock(), {}, "render-02", &meeting);
  const base::diagnostic::testing::LogCapture capture;
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                     .checkpoints = CheckpointsAt(RunStart::kResume),
                     .control = nullptr,
                 },
                 StillClock());
  const std::string logged = capture.Text();
  EXPECT_TRUE(logged.contains(resuming)) << resuming << "\n" << logged;
  EXPECT_EQ(first.Join(), network::service::RunEnd::kRunEnded);
  EXPECT_EQ(second.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kNone);
  EXPECT_EQ(figures->render_nodes.size(), 2U);
  // Only the second frame renders, and every pass of it is folded once.
  ASSERT_EQ(figures->products.size(), 2U);
  for (const ProductFrameFigures& product : figures->products) {
    EXPECT_EQ(product.frame.Value(), 1U);
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded.Value(), samples) << product.file;
    EXPECT_EQ(scripted::OneZone(product.folded), PassCount(samples))
        << product.file;
  }
  EXPECT_FALSE(std::filesystem::exists(out / "checkpoint.0002"));
  for (const int frame : {1, 2}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// Runs frames 1 and 2 of GuidedStage, guided, into `out`, until the own
// render node's device asks to suspend in the middle of frame 2.
void SuspendGuided(const StageRender& local, const std::filesystem::path& out) {
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  checkpoint::RunControl control;
  SuspendingDevice suspending(control);
  TestRenderNode node(network, out / "node", clock.AsClock(), {&suspending},
                      "render-01", nullptr, nullptr, StillClock(),
                      network::protocol::NodeOrigin::kForked);
  RunRequest request{
      .scene = local.scene().string(),
      .settings = {},
      .idle_gpus = {},
      .directory = out.string(),
      .time_codes = {base::quantity::TimeCode(1.0),
                     base::quantity::TimeCode(2.0)},
      .display = nullptr,
      .writing = {},
      .frame_ended = {},
      .checkpoints = CheckpointsAt(RunStart::kNew),
      .control = &control,
  };
  request.own = OwnRenderNode::kForked;
  const auto figures = Coordinate(network, request, StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kLeft);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->stopped, checkpoint::RunStop::kSuspend);
  ASSERT_EQ(figures->frames.size(), 1U);
  EXPECT_EQ(figures->frames.front().guiding.outcome, GuidingOutcome::kGuided);
}

// The request that resumes the run that SuspendGuided suspended in `out`,
// with or without a render node of the coordinator node's own, as `own` says.
RunRequest ResumeOfGuided(const StageRender& local,
                          const std::filesystem::path& out, OwnRenderNode own) {
  RunRequest request{
      .scene = local.scene().string(),
      .settings = {},
      .idle_gpus = {},
      .directory = out.string(),
      .time_codes = {base::quantity::TimeCode(1.0),
                     base::quantity::TimeCode(2.0)},
      .display = nullptr,
      .writing = {},
      .frame_ended = {},
      .checkpoints = CheckpointsAt(RunStart::kResume),
      .control = nullptr,
  };
  request.own = own;
  return request;
}

// Resumes the run that SuspendGuided suspended in `out`, with the own render
// node. Expects every pass of frame 2 to be folded once, and returns how
// frame 2 was guided.
std::optional<GuidingOutcome> ResumeGuided(const StageRender& local,
                                           const std::filesystem::path& out) {
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, out / "resumed", clock.AsClock(), {},
                      "render-02", nullptr, nullptr, StillClock(),
                      network::protocol::NodeOrigin::kForked);
  const auto figures =
      Coordinate(network, ResumeOfGuided(local, out, OwnRenderNode::kForked),
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  if (!figures.has_value() || figures->frames.size() != 1) {
    ADD_FAILURE() << (figures.has_value() ? "no frame"
                                          : figures.error().message());
    return std::nullopt;
  }
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(scripted::OneZone(product.folded), PassCount(samples))
        << product.file;
  }
  EXPECT_FALSE(std::filesystem::exists(out / "checkpoint.0002"));
  return figures->frames.front().guiding.outcome;
}

// A guided run suspended in the middle of a frame resumes with a render node
// of its own: the resumed frame learns again and is guided, and every pass of
// the frame is folded once.
TEST_F(CoordinatorNodeTest, AGuidedRunResumesGuided) {
  auto local = StageRender::Open(GuidedStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "own";
  std::filesystem::create_directories(out);

  SuspendGuided(**local, out);
  EXPECT_EQ(ResumeGuided(**local, out), GuidingOutcome::kGuided);
}

// A guided run does not resume without a render node of its own, as with
// --devices=none,cpu: the rest of its frame would render unguided. The resume
// fails before anything renders, and the frame's checkpoint stays.
TEST_F(CoordinatorNodeTest, AGuidedRunDoesNotResumeWithNoRenderNodeOfItsOwn) {
  auto local = StageRender::Open(GuidedStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "none";
  std::filesystem::create_directories(out);
  SuspendGuided(**local, out);

  network::transport::InMemoryNetwork network;
  const auto figures =
      Coordinate(network, ResumeOfGuided(**local, out, OwnRenderNode::kNone),
                 StillClock());

  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_NE(figures.error().message().find("--devices=none,cpu forks none"),
            std::string_view::npos)
      << figures.error().message();
  EXPECT_TRUE(std::filesystem::exists(out / "checkpoint.0002"));
}

// A frame whose write fails ends the run with the write's error, and the run
// resumes at that frame. The failure ends the run while the next frame renders.
// The run does not report the frame as ended. The checkpoint holds the frame
// that failed:
// - The first product was written before the failure, so its product film went
//   to the next frame. The checkpoint holds no pass of it, and the resumed run
//   renders it again.
// - The second product's write failed. The checkpoint holds all of its passes.
//
// The run, started again, then writes every frame.
TEST_F(CoordinatorNodeTest, AFrameWhoseWriteFailsEndsTheRunWhichResumesAtIt) {
  auto local = StageRender::Open(MovingStage());
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  // The first frame's second product cannot be written. At its path, as the
  // write starts, the test puts a directory that holds a file. umbra writes a
  // product under another name, then renames it to its path, and no file can be
  // renamed over such a directory.
  const std::filesystem::path blocked = out / "aux.0001.exr";
  {
    network::transport::InMemoryNetwork network;
    SteppedClock clock;
    TestRenderNode node(network, (*local)->directory() / "node",
                        clock.AsClock());
    std::vector<std::uint32_t> ended;
    const auto figures =
        Coordinate(network,
                   {
                       .scene = (*local)->scene().string(),
                       .settings = {},
                       .idle_gpus = {},
                       .directory = out.string(),
                       .time_codes = {base::quantity::TimeCode(1.0),
                                      base::quantity::TimeCode(2.0),
                                      base::quantity::TimeCode(3.0)},
                       .display = nullptr,
                       .writing =
                           [&blocked](base::quantity::FrameIndex frame) {
                             if (frame == base::quantity::FrameIndex(0)) {
                               std::filesystem::create_directories(blocked);
                               std::ofstream(blocked / "held") << "held";
                             }
                           },
                       .frame_ended =
                           [&ended](const FrameReport& report) {
                             ended.push_back(report.frame.Value());
                           },
                       .checkpoints = CheckpointsAt(RunStart::kNew),
                       .control = nullptr,
                   },
                   StillClock());
    EXPECT_NE(node.Join(), network::service::RunEnd::kRunEnded);
    ASSERT_FALSE(figures.has_value());
    EXPECT_TRUE(figures.error().message().contains("aux.0001.exr"))
        << figures.error().message();
    EXPECT_TRUE(ended.empty()) << "frame " << ended.front() << " reported";
    // Nothing after the failed frame is written. The coordinator node finds the
    // failure as it renders the next frame, and gives that frame up.
    EXPECT_FALSE(std::filesystem::exists(out / "beauty.0002.exr"));
    EXPECT_FALSE(std::filesystem::exists(out / "aux.0002.exr"));
    EXPECT_FALSE(std::filesystem::exists(out / "beauty.0003.exr"));

    const auto stored =
        checkpoint::ReadCheckpoint((out / "checkpoint.0001").string());
    ASSERT_TRUE(stored.has_value()) << stored.error().message();
    EXPECT_EQ(stored->frame.time_code, base::quantity::TimeCode(1.0));
    ASSERT_EQ(stored->frame.products.size(), 2U);
    EXPECT_EQ(checkpoint::LeastPassesOf(stored->frame.products.front()).Value(),
              0U);
    EXPECT_EQ(checkpoint::LeastPassesOf(stored->frame.products.back()).Value(),
              3U);
  }

  std::filesystem::remove_all(blocked);
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "again",
                      clock.AsClock());
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = out.string(),
                     .time_codes = {base::quantity::TimeCode(1.0),
                                    base::quantity::TimeCode(2.0),
                                    base::quantity::TimeCode(3.0)},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                     .checkpoints = CheckpointsAt(RunStart::kResume),
                     .control = nullptr,
                 },
                 StillClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_FALSE(std::filesystem::exists(out / "checkpoint.0001"));
  for (const int frame : {1, 2, 3}) {
    ASSERT_TRUE(RenderAsInRun(**local, frame).has_value());
    ExpectFrameOf(out, frame, **local);
  }
}

// A run without a cluster fails once the render node it counts on is gone. The
// run's command starts that render node. When it ends before it even connects,
// the coordinator node has no connection that closes, and would wait forever.
// So the run asks its caller, again and again, whether the render node may
// still join. Here the third answer is no, and the run fails with an error that
// says why.
TEST_F(CoordinatorNodeTest,
       FailsWithoutAClusterOnceTheRenderNodeAwaitedIsGone) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  int asked = 0;
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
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
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kUnavailable);
  EXPECT_TRUE(figures.error().message().contains("ended without joining it"))
      << figures.error().message();
  EXPECT_EQ(asked, 3);
  EXPECT_FALSE(std::filesystem::exists(out / "beauty.exr"));
}

// The coordinator node closes the stage before the run begins. It opens the
// stage only to read the settings of every frame and to compute the stage
// identity. A scene may take much of a machine's memory, and the render node
// may be on the same machine. So the coordinator node must not hold a second
// copy while the run renders.
//
// The test's scene has a payload, a file that OpenUSD loads with the scene, and
// no other stage of the test opens it. The run asks for the render node it
// counts on only once it has begun. At that moment, the test looks whether
// OpenUSD still holds the payload's file open
// (tests/coordinator/run/layer_registry.h).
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
  // This first shows that the look works: the payload's layer is open while a
  // stage of the scene is open, and closes with it.
  {
    const auto held = base::bridge::usd::Scene::Open(scene.string());
    ASSERT_TRUE(held.has_value()) << held.error().message();
    ASSERT_TRUE(test_support::LayerIsOpen(payload.string()));
  }
  ASSERT_FALSE(test_support::LayerIsOpen(payload.string()));

  network::transport::InMemoryNetwork network;
  std::optional<bool> payload_open;
  const auto figures = Coordinate(
      network,
      {
          .scene = scene.string(),
          .settings = {},
          .idle_gpus = {},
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

// A render node that is still joining keeps a run without a cluster going, even
// when the one that the run counts on is gone. The joining one is connected,
// and has not said that it is ready, as one that opens a large stage.
// Meanwhile, the run does not ask whether the other may still join. It fails
// only once the joining one is gone too.
TEST_F(CoordinatorNodeTest, AJoiningRenderNodeHoldsARunWhoseAwaitedIsGone) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  auto joining = network.Connect(network::transport::Endpoint{});
  ASSERT_TRUE(joining.has_value()) << joining.error().message();
  std::atomic<int> asked{0};
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::atomic<bool> ended{false};
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .idle_gpus = {},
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
  // The first message the render node receives is the run (kRun), which it
  // never answers. A Receive in memory never waits, so the test looks again
  // until the message comes.
  std::optional<network::transport::MessageKind> first;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!first.has_value() && std::chrono::steady_clock::now() < deadline) {
    const auto received =
        joining->control->Receive(std::chrono::milliseconds(0));
    ASSERT_TRUE(received.has_value()) << received.error().message();
    if (received->status == network::transport::ReceiveStatus::kMessage) {
      first = received->kind;
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  EXPECT_EQ(first, network::transport::MessageKind::kRun);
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

// A CPU device that commits a frame, and fails as it renders it, as a device
// that breaks down does.
class FailingDevice final : public device::pipeline::Device {
 public:
  [[nodiscard]] std::string_view name() const override { return "cpu1"; }

  std::expected<void, base::core::Error> Commit(
      const shared::prim::ChangeSet& changes) override {
    return inner_.Commit(changes);
  }

  [[nodiscard]] shared::metric::CommitFigures last_commit() const override {
    return inner_.last_commit();
  }

  std::expected<void, base::core::Error> Render(
      const shared::product::FrameParameters& /*frame*/,
      shared::pass::ImageTileCounter& /*passes*/,
      shared::film::HostFilm& /*film*/,
      shared::pass::BatchLog& /*batches*/) override {
    return std::unexpected(base::core::Error(base::core::ErrorCode::kInternal,
                                             "cpu1: an injected failure"));
  }

 private:
  device::cpu::CpuDevice inner_{base::identity::NumaNode{1}};
};

// A render node whose device fails leaves the run and says why. Another render
// node renders every pass. The run writes the image of a local render of the
// same stage.
TEST_F(CoordinatorNodeTest,
       ARenderNodeWhoseDeviceFailsLeavesAndTheRenderGoesOn) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  ASSERT_TRUE((*local)->RenderFrame().has_value());
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);

  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  FailingDevice failing_device;
  TestRenderNode failing(network, (*local)->directory() / "failing",
                         clock.AsClock(), {&failing_device}, "render-01");
  // The second render node connects once the first has left. So the first is
  // alone in the run, takes a pass, and fails on it. If both joined at once,
  // the second could render every pass before the first asked for one.
  TestRenderNode other(network, (*local)->directory() / "other",
                       clock.AsClock(), {}, "render-02", nullptr, &failing);
  // The run has a cluster, so it waits for the second render node once the
  // first has left.
  const auto figures = Coordinate(network,
                                  {
                                      .scene = (*local)->scene().string(),
                                      .settings = {},
                                      .idle_gpus = {},
                                      .directory = out.string(),
                                      .time_codes = {std::nullopt},
                                      .display = nullptr,
                                      .writing = {},
                                      .frame_ended = {},
                                      .cluster = Cluster::kYes,
                                  },
                                  StillClock());
  EXPECT_EQ(failing.Join(), network::service::RunEnd::kFailed);
  EXPECT_EQ(other.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_EQ(figures->render_nodes.size(), 2U);
  for (const RenderNodeRun& node : figures->render_nodes) {
    if (node.host == base::identity::HostName("render-01")) {
      EXPECT_NE(node.gone.find("cpu1: an injected failure"), std::string::npos)
          << node.gone;
    } else {
      EXPECT_TRUE(node.gone.empty()) << node.gone;
    }
  }
  for (const ProductFrameFigures& product : figures->products) {
    const std::uint32_t samples = product.product.Value() == 0 ? 6 : 3;
    EXPECT_EQ(product.passes_folded.Value(), samples) << product.file;
  }
  const auto beauty =
      base::bridge::oiio::ReadMultipartExr((out / "beauty.exr").string());
  ASSERT_TRUE(beauty.has_value()) << beauty.error().message();
  ExpectSameImage(VarOf(beauty->at(0), "color",
                        shared::product::RenderVarSource::kColor, 4),
                  ShownOf((*local)->Pixels("color", 0)), "color");
}

// A coordinator node of one frame of `local`'s stage, on a thread of its own.
// It writes its products in `out`.
class CoordinatorNodeThread {
 public:
  CoordinatorNodeThread(network::transport::InMemoryNetwork& network,
                        const StageRender& local,
                        const std::filesystem::path& out)
      : thread_([this, &network, scene = local.scene().string(),
                 directory = out.string()] {
          figures_ = Coordinate(network,
                                {
                                    .scene = scene,
                                    .settings = {},
                                    .idle_gpus = {},
                                    .directory = directory,
                                    .time_codes = {std::nullopt},
                                    .display = nullptr,
                                    .writing = {},
                                    .frame_ended = {},
                                },
                                StillClock());
        }) {}

  // Waits for the run to end, and gives what it did.
  std::expected<RunFigures, base::core::Error> Join() {
    thread_.join();
    return figures_;
  }

 private:
  std::expected<RunFigures, base::core::Error> figures_ = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread thread_;
};

// Joins a coordinator node of kStage as a render node whose stage identity
// `change` has altered. Expects the coordinator node to refuse it. `reason`
// gives the reason expected, from the coordinator node's own identity. The run
// then goes on with a render node of the same stage, and its figures keep the
// refusal.
void ExpectRefused(
    const std::function<void(shared::stage_identity::StageIdentity&)>& change,
    const std::function<
        std::string(const shared::stage_identity::StageIdentity&)>& reason) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("render-07"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  auto identity = (*local)->Identity();
  ASSERT_TRUE(identity.has_value()) << identity.error().message();
  const std::string refused_for = reason(*identity);
  change(*identity);
  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = shared::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *std::move(identity),
                      .load_time = {},
                      .compile_time = std::nullopt,
                  })
                  .has_value());
  const auto refusal = network::protocol::ReadRefusal(
      Expect(connection, network::transport::MessageKind::kRefused));
  ASSERT_TRUE(refusal.has_value());
  EXPECT_EQ(refusal->reason, refused_for);

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(figures->turned_away.front().number,
            base::identity::RenderNodeId{1});
  EXPECT_EQ(figures->turned_away.front().host,
            base::identity::HostName("render-07"));
  EXPECT_EQ(figures->turned_away.front().reason, refused_for);
  ASSERT_EQ(figures->render_nodes.size(), 1U);
  EXPECT_EQ(figures->render_nodes.front().number,
            base::identity::RenderNodeId{2});
}

// The coordinator node hears the heartbeats of a render node that is not ready,
// and keeps it as joining. The render node sends three heartbeats, as while its
// stage opens. Then it says it is ready, and is accepted. It takes no part in
// the run before that: it receives nothing but heartbeats between kRun and
// kAccepted. Another render node renders the run.
TEST_F(CoordinatorNodeTest, HearsTheHeartbeatsOfARenderNodeThatIsNotReady) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("render-05"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  for (int beat = 0; beat < 3; ++beat) {
    ASSERT_TRUE(
        network::protocol::Send(connection, network::protocol::NodeHeartbeat{})
            .has_value());
  }
  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = shared::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::nullopt,
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  connection.Close();
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_TRUE(figures->turned_away.empty());
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.front().host,
            base::identity::HostName("render-05"));
}

// The waits of the render node of host `host`, as the process's board of waits
// shows them (include/umbra/base/machine/live_waits.h). Looks for up to 10 s,
// until the board shows a wait on the disk of `disk`. None when that does not
// come.
std::optional<base::machine::LiveWaits> AwaitWaits(
    const base::identity::HostName& host, std::chrono::nanoseconds disk) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    for (const base::machine::LiveWaits& waits :
         base::machine::ReadLiveWaits()) {
      if (waits.host == host && waits.latest.waits.disk == disk) {
        return waits;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return std::nullopt;
}

// A heartbeat of frame 0 that holds nothing but the sampled waits `disk`
// and `network`.
network::protocol::NodeHeartbeat WaitsBeat(std::chrono::nanoseconds disk,
                                           std::chrono::nanoseconds network) {
  return {
      .frame = base::quantity::FrameIndex(0),
      .finished = {},
      .devices = {},
      .sampled_disk = disk,
      .sampled_network = network,
      .compiling = std::nullopt,
  };
}

// The coordinator node puts the waits that each heartbeat carries on the board
// of waits, under the render node's number and host. The progress lines read
// them there. It does so before the render node is ready, and after. Once the
// run has ended, the render node is off the board.
TEST_F(CoordinatorNodeTest, PostsTheSampledWaitsOfARenderNodeFromItsRunOn) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);
  const base::identity::HostName host("render-07");

  auto link = network.Connect(network::transport::Endpoint{}, host);
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  using std::chrono::milliseconds;
  ASSERT_TRUE(network::protocol::Send(
                  connection, WaitsBeat(milliseconds(100), milliseconds(0)))
                  .has_value());
  ASSERT_TRUE(network::protocol::Send(
                  connection, WaitsBeat(milliseconds(600), milliseconds(5)))
                  .has_value());
  const auto joining = AwaitWaits(host, milliseconds(600));
  ASSERT_TRUE(joining.has_value());
  EXPECT_EQ(joining->render_node, link->render_node);
  EXPECT_EQ(joining->latest.waits.network, milliseconds(5));
  ASSERT_TRUE(joining->before.has_value());
  EXPECT_EQ(joining->before->waits.disk, milliseconds(100));

  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = shared::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::nullopt,
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  ASSERT_TRUE(network::protocol::Send(
                  connection, WaitsBeat(milliseconds(900), milliseconds(5)))
                  .has_value());
  const auto ready = AwaitWaits(host, milliseconds(900));
  ASSERT_TRUE(ready.has_value());
  EXPECT_EQ(ready->first.disk, milliseconds(100));

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  connection.Close();
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_TRUE(std::ranges::none_of(base::machine::ReadLiveWaits(),
                                   [&](const base::machine::LiveWaits& waits) {
                                     return waits.host == host;
                                   }));
}

// The events of `shown` whose text begins with `prefix`, in order.
std::vector<base::diagnostic::testing::ProgressEvent> EventsOf(
    const base::diagnostic::testing::ProgressCapture& shown,
    std::string_view prefix) {
  std::vector<base::diagnostic::testing::ProgressEvent> events;
  for (base::diagnostic::testing::ProgressEvent& event : shown.Events()) {
    if (event.text.starts_with(prefix)) {
      events.push_back(std::move(event));
    }
  }
  return events;
}

// Whether `shown` holds, within 10 s, an event of the kind `kind` whose text
// begins with `prefix`.
bool AwaitEvent(const base::diagnostic::testing::ProgressCapture& shown,
                std::string_view prefix,
                base::diagnostic::testing::ProgressEvent::Kind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    if (std::ranges::any_of(EventsOf(shown, prefix), [kind](const auto& event) {
          return event.kind == kind;
        })) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

// A heartbeat of frame 0 that says the render node's gpu0 has compiled its
// programs for `compiling`.
network::protocol::NodeHeartbeat CompilingBeat(
    std::chrono::nanoseconds compiling) {
  return {
      .frame = base::quantity::FrameIndex(0),
      .finished = {},
      .devices = {},
      .sampled_disk = std::nullopt,
      .sampled_network = std::nullopt,
      .compiling = network::protocol::NodeCompile{.devices = {"gpu0"},
                                                  .time = compiling},
  };
}

// The coordinator node shows the compile of a joining render node's programs
// as a line of its own, once a heartbeat says it has lasted a second. A
// heartbeat of half a second shows nothing, since a cache's programs are ready
// in less. kReady ends the line, with the time that the render node measured.
// The frame's "Rendering" line begins only with the frame's first commit, so
// it holds none of the compile.
TEST_F(CoordinatorNodeTest, ShowsTheCompileOfARenderNodesProgramsUntilReady) {
  using Kind = base::diagnostic::testing::ProgressEvent::Kind;
  const base::diagnostic::testing::ProgressCapture shown;
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("render-08"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  const std::string compiling = std::format(
      "Compiling the GPU programs of render node {} (render-08): gpu0",
      link->render_node);
  ASSERT_TRUE(network::protocol::Send(
                  connection, CompilingBeat(std::chrono::milliseconds(500)))
                  .has_value());
  ASSERT_TRUE(network::protocol::Send(
                  connection, CompilingBeat(std::chrono::milliseconds(1500)))
                  .has_value());
  ASSERT_TRUE(AwaitEvent(shown, compiling, Kind::kBegan));
  EXPECT_EQ(EventsOf(shown, "Compiling").size(), 1U);
  EXPECT_TRUE(EventsOf(shown, "Rendering").empty());

  ASSERT_TRUE(network::protocol::Send(
                  connection,
                  network::protocol::NodeReady{
                      .devices = {{.name = "cpu0",
                                   .kind = shared::metric::DeviceKind::kCpu,
                                   .memory_bytes = base::quantity::Bytes()}},
                      .identity = *(*local)->Identity(),
                      .load_time = {},
                      .compile_time = std::chrono::milliseconds(8125),
                  })
                  .has_value());
  Expect(connection, network::transport::MessageKind::kAccepted);
  ASSERT_TRUE(AwaitEvent(shown, compiling, Kind::kFinished));
  const auto events = EventsOf(shown, compiling);
  ASSERT_EQ(events.size(), 2U);
  EXPECT_NEAR(events.back().time.count(), 8.125, 1e-6);
  EXPECT_TRUE(EventsOf(shown, "Rendering").empty());

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  connection.Close();
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_FALSE(EventsOf(shown, "Rendering").empty());
}

// The coordinator node turns away a render node that sends anything but a
// heartbeat, kReady or kBye before it is ready. The render node sends a
// heartbeat, which is fine, then says that it has committed a frame. The run's
// figures keep the reason, and the run goes on with another render node.
TEST_F(CoordinatorNodeTest, TurnsAwayARenderNodeThatCommitsBeforeItIsReady) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("render-06"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  network::transport::Connection& connection = *link->control;
  Expect(connection, network::transport::MessageKind::kRun);
  ASSERT_TRUE(
      network::protocol::Send(connection, network::protocol::NodeHeartbeat{})
          .has_value());
  ASSERT_TRUE(connection.Send(network::transport::MessageKind::kCommitted, {})
                  .has_value());

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(figures->turned_away.front().host,
            base::identity::HostName("render-06"));
  EXPECT_EQ(figures->turned_away.front().reason,
            "a committed message instead of joining");
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

// The coordinator node refuses a render node that has another version of one of
// the scene's files, and names the file. The digest of the first layer differs.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherLayersDigest) {
  ExpectRefused(
      [](shared::stage_identity::StageIdentity& identity) {
        ASSERT_FALSE(identity.layers.empty());
        identity.layers.front().sha1 = std::string(40, '0');
      },
      [](const shared::stage_identity::StageIdentity& coordinator_node) {
        return "another layers' digest: " +
               coordinator_node.layers.front().identifier + " differs";
      });
}

// The coordinator node refuses a render node whose colors convert through
// another OpenColorIO config, and names both configs. The same scene would give
// other colors.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherColorConfiguration) {
  const auto config = shared::stage_digest::ThisColorConfig();
  ASSERT_TRUE(config.has_value()) << config.error().message();
  ExpectRefused(
      [](shared::stage_identity::StageIdentity& identity) {
        identity.color_config = {.source = "/studio/config.ocio",
                                 .sha1 = std::string(40, '0')};
      },
      [&config](
          const shared::stage_identity::StageIdentity& /*coordinator_node*/) {
        return "another $OCIO: the coordinator node's is " + config->source +
               ", the render node's /studio/config.ocio";
      });
}

// The handshake refuses a render node of another build, before it reaches the
// run. The error on the render node's side and the warning on the coordinator
// node's both name that build's commit. The run goes on with a render node of
// this build.
TEST_F(CoordinatorNodeTest, RefusesARenderNodeOfAnotherBuild) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  const base::core::Build build{.version = "0.0.1",
                                .commit = "0123456789abcdef"};
  const base::diagnostic::testing::LogCapture capture;
  const auto older = network.ConnectAs(network::transport::Endpoint{}, build);
  const std::string build_warning = capture.Text();
  ASSERT_FALSE(older.has_value());
  EXPECT_NE(older.error().message().find("0123456789abcdef"),
            std::string_view::npos)
      << older.error().message();
  EXPECT_NE(build_warning.find("0123456789abcdef"), std::string::npos)
      << build_warning;

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

// The stage `usda`, with its RenderSettings prim's umbra:imageTileOrder set to
// `value`. Its settings author a resolution of (2, 2), after which the order
// goes.
std::string WithImageTileOrder(std::string usda, std::string_view value) {
  const std::string_view anchor = "int2 resolution = (2, 2)";
  usda.insert(usda.find(anchor) + anchor.size(),
              std::format("\n        uniform token umbra:imageTileOrder = "
                          "\"{}\"",
                          value));
  return usda;
}

// The coordinator node reads umbra:imageTileOrder from the RenderSettings
// prim, and sends it to each render node with the run. A stage that authors
// none sends Hilbert order.
TEST_F(CoordinatorNodeTest, SendsTheImageTileOrderOfTheSettingsWithTheRun) {
  for (const auto& [usda, expected] :
       {std::pair(WithImageTileOrder(scripted::StageOf(2), "spiral"),
                  shared::product::ImageTileOrder::kSpiral),
        std::pair(scripted::StageOf(2),
                  shared::product::ImageTileOrder::kHilbert)}) {
    auto stage = StageRender::Open(usda);
    ASSERT_TRUE(stage.has_value()) << stage.error().message();
    CoordinatorNodeRun run(std::shared_ptr<StageRender>(*std::move(stage)), 1,
                           Cluster::kNo, [](RunRequest& request) {
                             request.awaited = [] { return Awaited::kGone; };
                           });
    FakeRenderNode node(run, 1);
    const auto sent = node.Connect();
    ASSERT_TRUE(sent.has_value());
    EXPECT_EQ(sent->image_tile_order, expected);
    node.Vanish();
    EXPECT_FALSE(run.Result().has_value());
  }
}

// A value of umbra:imageTileOrder other than the three fails the run before it
// begins, with an error that names the prim and the three values.
TEST_F(CoordinatorNodeTest, RefusesAnImageTileOrderOtherThanTheThree) {
  auto local =
      StageRender::Open(WithImageTileOrder(scripted::StageOf(2), "morton"));
  ASSERT_TRUE(local.has_value()) << local.error().message();
  network::transport::InMemoryNetwork network;
  const auto figures =
      Coordinate(network,
                 {
                     .scene = (*local)->scene().string(),
                     .settings = {},
                     .idle_gpus = {},
                     .directory = (*local)->directory().string(),
                     .time_codes = {std::nullopt},
                     .display = nullptr,
                     .writing = {},
                     .frame_ended = {},
                 },
                 StillClock());
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kInvalidArgument);
  EXPECT_EQ(figures.error().message(),
            "render settings /Render/final: umbra:imageTileOrder must be "
            "hilbert, scanline or spiral");
}

// A render node that cannot open the scene at the run's path leaves instead of
// joining, and says why. The run's figures keep the reason and its host. The
// run goes on with a render node that can open the scene.
TEST_F(CoordinatorNodeTest, ARenderNodeThatCannotOpenTheSceneTakesNoPart) {
  auto local = StageRender::Open(kStage);
  ASSERT_TRUE(local.has_value()) << local.error().message();
  const std::filesystem::path out = (*local)->directory() / "cluster";
  std::filesystem::create_directories(out);
  network::transport::InMemoryNetwork network;
  CoordinatorNodeThread coordinating(network, **local, out);

  auto link = network.Connect(network::transport::Endpoint{},
                              base::identity::HostName("render-09"));
  ASSERT_TRUE(link.has_value()) << link.error().message();
  const network::service::RunEnd end = network::service::ServeRun(
      *link,
      {.devices = {{.name = "cpu0",
                    .kind = shared::metric::DeviceKind::kCpu,
                    .memory_bytes = base::quantity::Bytes()}}},
      [](const network::protocol::RunMessage&, shared::pass::ProductPasses&)
          -> std::expected<std::unique_ptr<network::service::NodeStage>,
                           base::core::Error> {
        return std::unexpected(base::core::Error(
            base::core::ErrorCode::kNotFound, "no such file"));
      });
  EXPECT_EQ(end, network::service::RunEnd::kFailed);

  SteppedClock clock;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock());
  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  const auto figures = coordinating.Join();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->turned_away.size(), 1U);
  EXPECT_EQ(
      figures->turned_away.front().reason,
      std::format("cannot open {}: no such file", (*local)->scene().string()));
  EXPECT_EQ(figures->turned_away.front().host,
            base::identity::HostName("render-09"));
  EXPECT_EQ(figures->render_nodes.size(), 1U);
}

// A render node stays in the run while the coordinator node's last write takes
// longer than kSilence. The coordinator node has nothing left to do but wait
// for that write. Its heartbeats go out from a thread of their own, so they go
// on. The render node judges the silence on the same clock, and hears them. So
// it stays, receives the end of the run, and sends its figures of that frame.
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
  const FrameWriting hold = [&](base::quantity::FrameIndex /*frame*/) {
    std::unique_lock lock(mutex);
    writing = true;
    changed.notify_all();
    changed.wait(lock, [&] { return written; });
  };
  network::transport::InMemoryNetwork network;
  SteppedClock clock;
  // The clock of both ends' silence stands still until the write starts.
  scripted::ManualClock liveness;
  TestRenderNode node(network, (*local)->directory() / "node", clock.AsClock(),
                      {}, "render-01", nullptr, nullptr, liveness.AsClock());
  std::expected<RunFigures, base::core::Error> figures = std::unexpected(
      base::core::Error(base::core::ErrorCode::kInternal, "not run"));
  std::thread coordinating([&] {
    figures = Coordinate(network,
                         {
                             .scene = (*local)->scene().string(),
                             .settings = {},
                             .idle_gpus = {},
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
       held <=
       network::protocol::kSilence + network::protocol::kHeartbeatInterval;
       held += network::protocol::kHeartbeatInterval) {
    liveness.Advance(network::protocol::kHeartbeatInterval);
    std::this_thread::sleep_for(kRealBeat);
  }
  {
    const std::scoped_lock lock(mutex);
    written = true;
  }
  changed.notify_all();
  coordinating.join();

  EXPECT_EQ(node.Join(), network::service::RunEnd::kRunEnded);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 1U);
  ASSERT_EQ(figures->frames.front().render_nodes.size(), 1U);
  const RenderNodeFrame& stayed = figures->frames.front().render_nodes.front();
  EXPECT_EQ(stayed.lost, RenderNodeFrame::Lost::kNo);
  ASSERT_TRUE(stayed.figures.has_value());
  EXPECT_EQ(stayed.figures->frame.Value(), 0U);
}

// The coordinator node keeps one commit of a render node for each frame, so
// what it keeps does not grow with the messages that the render node sends. A
// real render node commits a frame once, when the frame is announced to it.
//
// The render node here commits frame 0 as a real one does. It then commits
// frame 0 three times more. It also commits frame 7, which a run of one frame
// never announces. The coordinator node keeps the first commit of frame 0 and
// drops the others. The render node stays in the run, and renders the frame.
TEST_F(CoordinatorNodeTest, KeepsOneCommitOfEachFrameOfARenderNode) {
  CoordinatorNodeRun run(2, 1);
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  for (int again = 0; again < 3; ++again) {
    node.Commit(0);
  }
  node.Commit(7);

  EXPECT_EQ(node.Ask(0), (scripted::Passes{0, 2}));
  node.SendFilm(0, 0, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  EXPECT_EQ(node.Next().kind, network::transport::MessageKind::kEnd);

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 1U);
  const RenderNodeRun& stayed = figures->render_nodes.front();
  EXPECT_TRUE(stayed.gone.empty()) << stayed.gone;
  ASSERT_EQ(stayed.commits.size(), 1U);
  EXPECT_EQ(stayed.commits.front().frame.Value(), 0U);
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 2U);
}

// The coordinator node keeps the figures of the frames that the run has
// announced, so what it keeps does not grow with the frames that a render
// node names. A real render node sends its figures of a frame after it has
// rendered the frame: when the next frame is announced, or as the run ends.
//
// The render node here sends figures of frame 1 while frame 0 renders, before
// the run announces frame 1. The coordinator node drops them, and the render
// node stays in the run. It renders frame 0, and sends its figures of frame 0
// once frame 1 is announced, as a real one does. It renders frame 1, and
// leaves without sending figures of it. The report of frame 0 has the render
// node's figures. The report of frame 1 has none: the figures that came
// before the frame was announced are not kept.
TEST_F(CoordinatorNodeTest, KeepsTheFiguresOfTheFramesItHasAnnounced) {
  CoordinatorNodeRun run(2, 2);
  FakeRenderNode node(run, 1, 0, "render-01");
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  ASSERT_TRUE(node.SendFigures(1));
  EXPECT_EQ(node.Ask(0), (scripted::Passes{0, 2}));
  node.SendFilm(0, 0, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());

  ASSERT_EQ(node.AwaitFrame(), 1U);
  ASSERT_TRUE(node.SendFigures(0));
  EXPECT_EQ(node.Ask(1), (scripted::Passes{0, 2}));
  node.SendFilm(1, 0, 2);
  EXPECT_TRUE(node.NextZone().IsEmpty());
  node.Leave("it has rendered the run's frames");

  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->frames.size(), 2U);
  for (const FrameReport& report : figures->frames) {
    ASSERT_EQ(report.render_nodes.size(), 1U);
    EXPECT_EQ(report.render_nodes.front().lost, RenderNodeFrame::Lost::kNo);
  }
  const RenderNodeFrame& first = figures->frames.front().render_nodes.front();
  ASSERT_TRUE(first.figures.has_value());
  EXPECT_EQ(first.figures->frame.Value(), 0U);
  EXPECT_FALSE(figures->frames.back().render_nodes.front().figures.has_value());
  ASSERT_EQ(figures->products.size(), 2U);
  EXPECT_EQ(figures->products.front().passes_folded.Value(), 2U);
  EXPECT_EQ(figures->products.back().passes_folded.Value(), 2U);
}

}  // namespace
}  // namespace umbra::coordinator::run
