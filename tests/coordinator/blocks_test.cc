// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a coordinator (include/umbra/coordinator/coordinator.h)
// sizes the blocks of passes it hands out, against a render node the test
// plays by hand over an InMemoryNetwork, with a clock the test steps.
//
// A block holds the passes the render node renders in T at the rate the
// coordinator measured from its partial films: the passes of each film
// over the time since the last, or since the first block. So the test
// sends films of known passes at known times of the clock, and expects
// each block to be rate × T passes, at least 1, at most those left; a
// render node with no rate yet gets one pass per device; and a product
// frame starts from the rate of the same product at the frame before.
//
// Several render nodes: whichever asks while the frame has passes gets a
// block, none kept for another; once the passes run out, every render
// node is told so, and a request then waits for the next frame. A render
// node that joins mid-run is sent the frame in progress, and takes part
// from it.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <future>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stage_render.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/in_memory_transport.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"

namespace umbra::coordinator {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;
using ::umbra::delegate::StageRender;

// How long the test waits for a message it expects.
constexpr std::chrono::seconds kPatience{20};
// How long it waits to see that no message comes.
constexpr std::chrono::milliseconds kQuiet{300};

// A stage of one product of 2 × 2 pixels, whose color, of 4 channels,
// a film holds in 16 floats; its samples per pixel are the test's.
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
        float verticalAperture = 36
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Sphere "ball"
    {
        double radius = 1
    }
}

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </World/camera>
        int2 resolution = (2, 2)
        rel products = </Render/beauty>
    }

    def RenderProduct "beauty"
    {
        token productName = "beauty.exr"
        rel orderedVars = </Render/color>
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
        uniform token dataType = "color4f"
    }
}
)";

// The floats of a film of the stage's product.
constexpr std::size_t kFloats = 2 * 2 * 4;

// The stage with `samples` samples per pixel.
std::string StageOf(std::uint32_t samples) {
  std::string usda(kStage);
  const std::string_view anchor = "int2 resolution = (2, 2)";
  usda.insert(
      usda.find(anchor) + anchor.size(),
      "\n        int umbra:samplesPerPixel = " + std::to_string(samples));
  return usda;
}

// A clock that moves only when the test moves it.
class ManualClock {
 public:
  // It, as a Clock; reads it, which outlives the Clock.
  [[nodiscard]] remote::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::milliseconds(now_.load()));
    };
  }

  // Moves it on by `step`.
  void Advance(std::chrono::milliseconds step) { now_ += step.count(); }

 private:
  // Milliseconds since its epoch.
  std::atomic<std::int64_t> now_{0};
};

// A block's passes, as its first and the one after its last.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// A message the render node received: its kind, kNone for none, and its
// payload, copied.
struct Message {
  MessageKind kind = MessageKind::kNone;
  std::vector<std::byte> payload;
};

// The render node the test plays, of host `host` and `devices` devices,
// the last `sitting_out` of which every frame does not fit, which joins the
// coordinator of `network` and renders nothing: it sends the films the
// test tells it to.
class FakeRenderNode {
 public:
  FakeRenderNode(cluster::InMemoryNetwork& network, std::uint32_t devices,
                 std::uint32_t sitting_out = 0, std::string host = "render-01")
      : network_(&network),
        devices_(devices),
        sitting_out_(sitting_out),
        host_(std::move(host)) {}

  // Connects, reads the run, joins and is accepted; gives the run, none
  // when one of these fails.
  std::optional<remote::RunMessage> Join() {
    auto link = network_->Connect(cluster::Endpoint{});
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return std::nullopt;
    }
    link_ = *std::move(link);
    const Message run = Next();
    EXPECT_EQ(run.kind, MessageKind::kRun);
    auto read = remote::ReadRun(run.payload);
    if (!read.has_value()) {
      ADD_FAILURE() << "no run";
      return std::nullopt;
    }
    auto identity = StageIdentityOf(read->scene);
    if (!identity.has_value()) {
      ADD_FAILURE() << identity.error().message();
      return std::nullopt;
    }
    remote::NodeJoin join{.host = host_,
                          .devices = {},
                          .identity = *std::move(identity),
                          .load_time = {}};
    for (std::uint32_t index = 0; index < devices_; ++index) {
      join.devices.push_back(
          {.name = device::DeviceName(device::DeviceKind::kCpu,
                                      static_cast<int>(index)),
           .kind = device::DeviceKind::kCpu,
           .memory_bytes = 0});
    }
    EXPECT_TRUE(remote::Send(*control(), join).has_value());
    EXPECT_EQ(Next().kind, MessageKind::kAccepted);
    return *std::move(read);
  }

  // Reads the next frame announced and commits it; gives its number.
  std::uint32_t AwaitFrame() {
    const Message frame = Next();
    EXPECT_EQ(frame.kind, MessageKind::kFrame);
    const auto announced = remote::ReadFrame(frame.payload);
    EXPECT_TRUE(announced.has_value());
    const std::uint32_t number = announced.has_value() ? announced->frame : 0;
    remote::CommittedFrame committed{.frame = number, .devices = {}};
    for (std::uint32_t index = 0; index < devices_; ++index) {
      committed.devices.push_back({
          .fit = index + sitting_out_ < devices_ ? remote::DeviceFit::kFits
                                                 : remote::DeviceFit::kSatOut,
          .held_bytes = 0,
      });
    }
    EXPECT_TRUE(remote::Send(*control(), committed).has_value());
    return number;
  }

  // Asks for passes of frame `frame` and gives the block that answers.
  Passes Ask(std::uint32_t frame) {
    AskOnly(frame);
    const device::PassBatch block = NextBlock();
    return {block.first, block.end};
  }

  // Asks for passes of frame `frame`, and reads no answer.
  void AskOnly(std::uint32_t frame) {
    EXPECT_TRUE(remote::Send(*control(), remote::PassRequest{.frame = frame})
                    .has_value());
  }

  // Whether it receives no message for a while.
  bool StaysQuiet() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kQuiet) {
      const auto received = control()->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() ||
          received->status != ReceiveStatus::kTimedOut) {
        ADD_FAILURE() << (received.has_value() &&
                                  received->status == ReceiveStatus::kMessage
                              ? cluster::MessageKindName(received->kind)
                              : "closed");
        return false;
      }
    }
    return true;
  }

  // The next block it receives: an empty one says the product has no
  // pass left.
  device::PassBatch NextBlock() {
    const Message block = Next();
    EXPECT_EQ(block.kind, MessageKind::kBlock);
    const auto read = remote::ReadBlock(block.payload);
    EXPECT_TRUE(read.has_value());
    return read.has_value() ? read->passes
                            : device::PassBatch{.first = 0, .end = 0};
  }

  // Says a partial film of frame `frame` holding passes [first, end) is
  // due, and sends it once the coordinator lets it.
  void SendFilm(std::uint32_t frame, std::uint32_t first, std::uint32_t end) {
    const remote::ProductFrame product{.frame = frame, .product = 0};
    EXPECT_TRUE(remote::Send(*control(), remote::FilmReady{.product = product})
                    .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    std::vector<float> means(kFloats, 0.5F);
    const std::array planes = {device::FilmVar{
        .source = device::VarSource::kColor,
        .pixels = means,
        .channels = 4,
    }};
    EXPECT_TRUE(remote::SendFilm(
                    *control(), product,
                    device::PassRanges{{.first = first, .end = end}}, planes)
                    .has_value());
  }

  // The next message, waiting for it.
  Message Next() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kPatience) {
      const auto received = control()->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return {};
      }
      if (received->status == ReceiveStatus::kMessage) {
        return {
            .kind = received->kind,
            .payload = {received->payload.begin(), received->payload.end()},
        };
      }
    }
    return {};
  }

 private:
  [[nodiscard]] cluster::Connection* control() { return link_.control.get(); }

  cluster::InMemoryNetwork* network_;
  std::uint32_t devices_;
  std::uint32_t sitting_out_;
  std::string host_;
  cluster::Link link_;
};

// The coordinator's run of the stage with `samples` samples per pixel, of
// `frames` frames, with T `film_interval`, on a thread of its own, as the
// test's render node joins it.
class CoordinatorRun {
 public:
  CoordinatorRun(std::uint32_t samples, std::size_t frames,
                 std::chrono::milliseconds film_interval) {
    auto stage = StageRender::Open(StageOf(samples));
    if (!stage.has_value()) {
      ADD_FAILURE() << stage.error().message();
      return;
    }
    stage_ = *std::move(stage);
    const std::filesystem::path out = stage_->directory() / "cluster";
    std::filesystem::create_directories(out);
    request_ = {
        .scene = stage_->scene().string(),
        .settings = {},
        .directory = out.string(),
        .frames = std::vector<std::optional<double>>(frames),
        .film_interval = film_interval,
        .display = nullptr,
        .writing = {},
    };
    for (std::size_t frame = 0; frame < frames; ++frame) {
      request_.frames.at(frame) = static_cast<double>(frame + 1);
    }
    figures_ = std::async(std::launch::async, [this] {
      return Coordinate(network_, request_, clock_.AsClock());
    });
  }

  // How the run ended, once it has.
  std::expected<RunFigures, core::Error> Result() { return figures_.get(); }

  // The network its render nodes join through, and its clock.
  [[nodiscard]] cluster::InMemoryNetwork& network() { return network_; }
  [[nodiscard]] ManualClock& clock() { return clock_; }

 private:
  std::unique_ptr<StageRender> stage_;
  cluster::InMemoryNetwork network_;
  ManualClock clock_;
  RunRequest request_;
  std::future<std::expected<RunFigures, core::Error>> figures_;
};

class BlocksTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    ASSERT_TRUE(StageRender::Initialize().has_value());
  }
};

// A render node of 2 devices, given T = 2 s in its run, gets a first block
// of 2 passes, one per device; then 2 passes a second, measured from its
// first film, make blocks of 4; then 4 passes in half a second make 8 a
// second, and a block of 16, cut to the 14 passes left.
TEST_F(BlocksTest, SizesABlockToRenderInTAtTheMeasuredRate) {
  CoordinatorRun run(20, 1, std::chrono::milliseconds(2000));
  FakeRenderNode node(run.network(), 2);
  const auto joined = node.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->film_interval, std::chrono::seconds(2));
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 6}));
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(frame, 2, 6);
  EXPECT_EQ(node.Ask(frame), (Passes{6, 20}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  node.SendFilm(frame, 6, 20);

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().films, 3U);
}

// With no rate yet, the first block is one pass per device that fit the
// frame: a render node of 3 devices, one of which sits the frame out, gets
// 2 passes.
TEST_F(BlocksTest, AFirstBlockIsOnePassPerDeviceThatFitTheFrame) {
  CoordinatorRun run(4, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 3, 1);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(frame, 0, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 4}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  node.SendFilm(frame, 2, 4);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  ASSERT_TRUE(run.Result().has_value());
}

// A rate never falls below a pass per block: a render node of 1 device
// that took 10 s over its first pass, with T = 1 s, gets blocks of 1.
TEST_F(BlocksTest, HandsOutOnePassAtLeast) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());
  const std::uint32_t frame = node.AwaitFrame();

  EXPECT_EQ(node.Ask(frame), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(10000));
  node.SendFilm(frame, 0, 1);
  EXPECT_EQ(node.Ask(frame), (Passes{1, 2}));
  node.SendFilm(frame, 1, 2);
  EXPECT_EQ(node.Ask(frame), (Passes{2, 3}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  node.SendFilm(frame, 2, 3);

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// A render node of 1 device renders 2 passes a second at frame 0, with
// T = 1 s; at frame 1 its first block is 2 passes, the rate of the same
// product at the frame before, not 1 for its device.
TEST_F(BlocksTest, StartsAProductFrameFromTheRateOfTheFrameBefore) {
  CoordinatorRun run(4, 2, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 1);
  ASSERT_TRUE(node.Join().has_value());

  const std::uint32_t first = node.AwaitFrame();
  EXPECT_EQ(node.Ask(first), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(first, 0, 1);
  EXPECT_EQ(node.Ask(first), (Passes{1, 3}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(first, 1, 3);
  EXPECT_EQ(node.Ask(first), (Passes{3, 4}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  run.clock().Advance(std::chrono::milliseconds(500));
  node.SendFilm(first, 3, 4);

  const std::uint32_t second = node.AwaitFrame();
  EXPECT_EQ(second, 1U);
  EXPECT_EQ(node.Ask(second), (Passes{0, 2}));
  run.clock().Advance(std::chrono::milliseconds(1000));
  node.SendFilm(second, 0, 2);
  EXPECT_EQ(node.Ask(second), (Passes{2, 4}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  node.SendFilm(second, 2, 4);

  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// Two render nodes of 1 device each ask in turn, each getting the next
// block, whichever asks; once the last pass is handed, both are told the
// product has no pass left, and their films make the frame whole.
TEST_F(BlocksTest, AnyRenderNodeThatAsksGetsABlockWhileTheFrameHasPasses) {
  CoordinatorRun run(3, 1, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  ASSERT_TRUE(second.Join().has_value());
  ASSERT_EQ(second.AwaitFrame(), 0U);

  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));
  EXPECT_EQ(second.Ask(0), (Passes{1, 2}));
  EXPECT_EQ(second.Ask(0), (Passes{2, 3}));
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  first.SendFilm(0, 0, 1);
  second.SendFilm(0, 1, 3);

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(0).host, "render-01");
  EXPECT_EQ(figures->render_nodes.at(1).host, "render-02");
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().passes_folded, 3U);
  EXPECT_EQ(figures->products.front().films, 2U);
}

// A render node that asks once every pass of the frame is handed is told
// that none is left, and its request waits: nothing more answers it until
// the frame's films are folded and the next frame is announced, whose
// passes it then gets.
TEST_F(BlocksTest, ARequestAtTheFramesEndWaitsForTheNextFrame) {
  CoordinatorRun run(2, 2, std::chrono::milliseconds(1000));
  FakeRenderNode node(run.network(), 2);
  ASSERT_TRUE(node.Join().has_value());
  ASSERT_EQ(node.AwaitFrame(), 0U);
  EXPECT_EQ(node.Ask(0), (Passes{0, 2}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());

  node.AskOnly(0);
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  EXPECT_TRUE(node.StaysQuiet());
  node.SendFilm(0, 0, 2);

  EXPECT_EQ(node.AwaitFrame(), 1U);
  EXPECT_EQ(node.Ask(1), (Passes{0, 2}));
  EXPECT_TRUE(node.NextBlock().IsEmpty());
  node.SendFilm(1, 0, 2);
  EXPECT_EQ(node.Next().kind, MessageKind::kEnd);
  EXPECT_TRUE(run.Result().has_value());
}

// A render node that joins while the second of two frames renders is sent
// that frame in its run, is announced it once accepted, and takes passes
// of it beside the render node that rendered the first.
TEST_F(BlocksTest, ARenderNodeJoiningMidRunTakesPartFromTheCurrentFrame) {
  CoordinatorRun run(4, 2, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));
  run.clock().Advance(std::chrono::milliseconds(250));
  first.SendFilm(0, 0, 1);
  EXPECT_EQ(first.Ask(0), (Passes{1, 4}));
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  first.SendFilm(0, 1, 4);
  ASSERT_EQ(first.AwaitFrame(), 1U);
  EXPECT_EQ(first.Ask(1), (Passes{0, 4}));
  EXPECT_TRUE(first.NextBlock().IsEmpty());

  // The first render node holds every pass of frame 1 but has sent none:
  // the second joins mid-frame, and is told none is left of it.
  FakeRenderNode second(run.network(), 1, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame, 1U);
  EXPECT_EQ(second.AwaitFrame(), 1U);
  second.AskOnly(1);
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  first.SendFilm(1, 0, 4);

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->render_nodes.size(), 2U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.size(), 1U);
  EXPECT_EQ(figures->render_nodes.at(1).commits.front().frame, 1U);
}

// A render node that joins mid-frame, while passes are left, gets a block
// of the frame in progress at its first request.
TEST_F(BlocksTest, ARenderNodeJoiningMidFrameTakesItsPassesLeft) {
  CoordinatorRun run(4, 1, std::chrono::milliseconds(1000));
  FakeRenderNode first(run.network(), 1, 0, "render-01");
  ASSERT_TRUE(first.Join().has_value());
  ASSERT_EQ(first.AwaitFrame(), 0U);
  EXPECT_EQ(first.Ask(0), (Passes{0, 1}));

  FakeRenderNode second(run.network(), 2, 0, "render-02");
  const auto joined = second.Join();
  ASSERT_TRUE(joined.has_value());
  EXPECT_EQ(joined->current_frame, 0U);
  ASSERT_EQ(second.AwaitFrame(), 0U);
  EXPECT_EQ(second.Ask(0), (Passes{1, 3}));
  EXPECT_EQ(first.Ask(0), (Passes{3, 4}));
  EXPECT_TRUE(first.NextBlock().IsEmpty());
  EXPECT_TRUE(second.NextBlock().IsEmpty());
  first.SendFilm(0, 0, 1);
  second.SendFilm(0, 1, 3);
  first.SendFilm(0, 3, 4);

  EXPECT_EQ(first.Next().kind, MessageKind::kEnd);
  EXPECT_EQ(second.Next().kind, MessageKind::kEnd);
  const auto figures = run.Result();
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ASSERT_EQ(figures->products.size(), 1U);
  EXPECT_EQ(figures->products.front().folded,
            device::PassRanges({{.first = 0, .end = 4}}));
}

}  // namespace
}  // namespace umbra::coordinator
