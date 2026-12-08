// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A coordinator's run (include/umbra/coordinator/coordinator.h) of a stage
// of one small product, on a thread of its own with a clock the test
// steps, and render nodes the test plays by hand over its InMemoryNetwork,
// which render nothing and send the messages the test tells them to: the
// harness of the tests of how a coordinator hands out passes and survives
// its render nodes.

#ifndef UMBRA_TESTS_COORDINATOR_FAKE_RENDER_NODE_H_
#define UMBRA_TESTS_COORDINATOR_FAKE_RENDER_NODE_H_

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "stage_render.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/usd/scene.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::scripted {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;
using ::umbra::delegate::StageRender;

// How long the test waits for a message it expects.
inline constexpr std::chrono::seconds kPatience{20};
// How long it waits to see that no message comes.
inline constexpr std::chrono::milliseconds kQuiet{300};

// A stage of one product of 2 × 2 pixels, whose color, of 4 channels,
// a film holds in 16 floats; its samples per pixel are the test's.
inline constexpr std::string_view kStage = R"(#usda 1.0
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

// The pixels of the stage's product, and the floats of its color's plane.
inline constexpr std::size_t kPixels = 2 * 2;
inline constexpr std::size_t kFloats = kPixels * 4;

// The stage with `samples` samples per pixel, of `products` products,
// 1 or 2: the second, "second.exr", sees what the first sees.
inline std::string StageOf(std::uint32_t samples, std::uint32_t products = 1) {
  std::string usda(kStage);
  const std::string_view anchor = "int2 resolution = (2, 2)";
  usda.insert(
      usda.find(anchor) + anchor.size(),
      "\n        int umbra:samplesPerPixel = " + std::to_string(samples));
  if (products > 1) {
    const std::string_view rel = "rel products = </Render/beauty>";
    usda.replace(usda.find(rel), rel.size(),
                 "rel products = [</Render/beauty>, </Render/second>]");
    const std::string_view product = "    def RenderVar \"color\"";
    usda.insert(usda.find(product), R"(    def RenderProduct "second"
    {
        token productName = "second.exr"
        rel orderedVars = </Render/color>
    }

)");
  }
  return usda;
}

// The identity of the stage of the file `scene`, as the coordinator computes
// it for its run: the layers ext::usd::Scene reads, digested by
// render::IdentityOf (include/umbra/render/stage_identity.h). A render node
// the test plays opens no session, so it joins with this one. Fails as
// opening the stage does, and when a layer cannot be read.
inline std::expected<render::StageIdentity, core::Error> IdentityOfScene(
    const std::string& scene) {
  auto stage = ext::usd::Scene::Open(scene);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  std::vector<render::LayerSource> sources;
  for (ext::usd::UsedLayer& layer : stage->UsedLayers()) {
    sources.push_back({
        .identifier = std::move(layer.identifier),
        .file = std::move(layer.file),
        .text = std::move(layer.text),
    });
  }
  return render::IdentityOf(sources);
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
// test tells it to, and, as the run ends, its figures of the last frame,
// as a render node does.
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
    auto identity = IdentityOfScene(read->scene);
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
    frame_ = number;
    remote::CommittedFrame committed{
        .frame = number, .devices = {}, .views = {}};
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

  // Whether it receives no message for a while, the coordinator's
  // heartbeats aside.
  bool StaysQuiet() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kQuiet) {
      const auto received = control()->Receive(std::chrono::milliseconds(20));
      if (received.has_value() && received->status == ReceiveStatus::kMessage &&
          received->kind == MessageKind::kHeartbeat) {
        continue;
      }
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

  // The next block it receives, with its product frame.
  remote::PassBlock NextProductBlock() {
    const Message block = Next();
    EXPECT_EQ(block.kind, MessageKind::kBlock);
    const auto read = remote::ReadBlock(block.payload);
    EXPECT_TRUE(read.has_value());
    return read.value_or(remote::PassBlock{
        .product = {.frame = 0, .product = 0},
        .passes = {.first = 0, .end = 0},
        .film_interval = remote::kFirstFilmInterval,
    });
  }

  // Asks for passes of frame `frame` and gives the block that answers,
  // with its product frame.
  remote::PassBlock AskProduct(std::uint32_t frame) {
    AskOnly(frame);
    return NextProductBlock();
  }

  // Says a partial film of frame `frame` holding passes [first, end) is
  // due, and sends it once the coordinator lets it.
  void SendFilm(std::uint32_t frame, std::uint32_t first, std::uint32_t end) {
    SendFilmOf(frame, device::PassRanges{{.first = first, .end = end}});
  }

  // As SendFilm, of the `product`th product of the frame.
  void SendProductFilm(std::uint32_t frame, std::uint32_t product,
                       std::uint32_t first, std::uint32_t end) {
    SendFilmOf(frame, device::PassRanges{{.first = first, .end = end}},
               product);
  }

  // Says a partial film of frame `frame` holding the passes of `ranges` is
  // due, of its `index`th product, and sends it once the coordinator lets
  // it.
  void SendFilmOf(std::uint32_t frame, const device::PassRanges& ranges,
                  std::uint32_t index = 0) {
    const remote::ProductFrame product{.frame = frame, .product = index};
    EXPECT_TRUE(remote::Send(*control(), remote::FilmReady{.product = product})
                    .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    std::vector<float> counts(kPixels, static_cast<float>(ranges.passes()));
    std::vector<float> means(kFloats, 0.5F);
    const std::array planes = {device::FilmVar{
        .source = device::VarSource::kColor,
        .pixels = means,
        .channels = 4,
    }};
    EXPECT_TRUE(remote::SendFilm(*control(), product, ranges,
                                 {.counts = counts, .vars = planes})
                    .has_value());
  }

  // Says a partial film of frame `frame` holding passes [first, end) is
  // due, and once the coordinator lets it, moves `clock`, the
  // coordinator's, on by `cost` before it sends it: the film costs the
  // coordinator `cost`, from its grant to its fold. It beats every 2 s of
  // the clock meanwhile, so that the coordinator does not hold it silent.
  void SendFilmCosting(std::uint32_t frame, std::uint32_t first,
                       std::uint32_t end, ManualClock& clock,
                       std::chrono::milliseconds cost) {
    const remote::ProductFrame product{.frame = frame, .product = 0};
    const device::PassRanges ranges{{.first = first, .end = end}};
    EXPECT_TRUE(remote::Send(*control(), remote::FilmReady{.product = product})
                    .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    constexpr std::chrono::milliseconds kBeat{2000};
    for (std::chrono::milliseconds left = cost; left.count() > 0;
         left -= kBeat) {
      clock.Advance(std::min(left, kBeat));
      Beat(frame);
    }
    std::vector<float> counts(kPixels, static_cast<float>(ranges.passes()));
    std::vector<float> means(kFloats, 0.5F);
    const std::array planes = {device::FilmVar{
        .source = device::VarSource::kColor,
        .pixels = means,
        .channels = 4,
    }};
    EXPECT_TRUE(remote::SendFilm(*control(), product, ranges,
                                 {.counts = counts, .vars = planes})
                    .has_value());
  }

  // Says a partial film of frame `frame` holding passes [first, end) is
  // due, and once the coordinator lets it, sends its header only: a film
  // cut short as the render node is lost.
  void SendFilmHead(std::uint32_t frame, std::uint32_t first,
                    std::uint32_t end) {
    const remote::ProductFrame product{.frame = frame, .product = 0};
    const device::PassRanges ranges{{.first = first, .end = end}};
    EXPECT_TRUE(remote::Send(*control(), remote::FilmReady{.product = product})
                    .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    std::vector<float> counts(kPixels, static_cast<float>(ranges.passes()));
    std::vector<float> means(kFloats, 0.5F);
    const std::array planes = {device::FilmVar{
        .source = device::VarSource::kColor,
        .pixels = means,
        .channels = 4,
    }};
    remote::FilmSender film(product, ranges, counts, planes);
    EXPECT_TRUE(film.SendNext(*control()).has_value());
  }

  // Sends a heartbeat of frame `frame`, with no pass finished.
  void Beat(std::uint32_t frame) {
    EXPECT_TRUE(remote::Send(*control(), remote::NodeHeartbeat{.frame = frame,
                                                               .finished = {0}})
                    .has_value());
  }

  // Leaves the run, for `reason`, with `message`.
  void Leave(const std::string& reason, const std::string& message = {}) {
    EXPECT_TRUE(remote::Send(*control(), remote::NodeLeave{.reason = reason,
                                                           .message = message,
                                                           .figures = {}})
                    .has_value());
  }

  // Closes its connection, as a render node that vanishes does.
  void Vanish() { control()->Close(); }

  // Sends a message of `kind` whose payload is `payload`, as it is: one
  // that does not decode, when it is not what the kind lays out.
  void SendRaw(MessageKind kind, std::span<const std::byte> payload) {
    EXPECT_TRUE(control()->Send(kind, payload).has_value());
  }

  // Sends a chunk of a film of the first product of frame `frame` that
  // holds `floats` floats: one beyond its film when the film it follows
  // has fewer left. FilmSender never sends more than its film holds, so the
  // chunk is laid out here, as src/remote/protocol.cc lays it out: the
  // product frame's two numbers, then the floats' bytes.
  void SendChunk(std::uint32_t frame, std::size_t floats) {
    const remote::ProductFrame product{.frame = frame, .product = 0};
    std::vector<std::byte> payload;
    const auto put = [&payload](std::span<const std::byte> bytes) {
      payload.insert(payload.end(), bytes.begin(), bytes.end());
    };
    put(std::as_bytes(std::span(&product.frame, 1)));
    put(std::as_bytes(std::span(&product.product, 1)));
    const std::vector<float> means(floats, 0.5F);
    put(std::as_bytes(std::span(means)));
    SendRaw(MessageKind::kFilmChunk, payload);
  }

  // Sends its figures of frame `frame`: its devices, by name, none of
  // which rendered a pass, as far as the figures go; gives whether they
  // went.
  bool SendFigures(std::uint32_t frame) {
    remote::RenderNodeFigures figures;
    figures.frame = frame;
    for (std::uint32_t index = 0; index < devices_; ++index) {
      figures.devices.push_back({
          .name = device::DeviceName(device::DeviceKind::kCpu,
                                     static_cast<int>(index)),
          .fit = index + sitting_out_ < devices_ ? render::CommitFit::kFits
                                                 : render::CommitFit::kSatOut,
          .commit = {},
          .products = {},
          .waiting = {},
      });
    }
    return remote::Send(*control(), figures).has_value();
  }

  // The next message, a heartbeat or any other, waiting for it; one of kind
  // kNone once the connection is closed.
  Message NextAny() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kPatience) {
      const auto received = control()->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return {};
      }
      if (received->status == ReceiveStatus::kMessage) {
        return Received(*received);
      }
    }
    return {};
  }

  // The next message, the coordinator's heartbeats aside, waiting for it;
  // one of kind kNone once the connection is closed.
  Message Next() {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < kPatience) {
      const auto received = control()->Receive(std::chrono::milliseconds(20));
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return {};
      }
      if (received->status == ReceiveStatus::kMessage &&
          received->kind != MessageKind::kHeartbeat) {
        return Received(*received);
      }
    }
    return {};
  }

 private:
  // `received`, copied; the run's end has it send its figures of the
  // last frame first, as a render node does, unless the coordinator has
  // closed already, as a run cancelled does.
  Message Received(const cluster::Received& received) {
    Message message{
        .kind = received.kind,
        .payload = {received.payload.begin(), received.payload.end()},
    };
    if (message.kind == MessageKind::kEnd) {
      static_cast<void>(SendFigures(frame_));
    }
    return message;
  }

  [[nodiscard]] cluster::Connection* control() { return link_.control.get(); }

  cluster::InMemoryNetwork* network_;
  std::uint32_t devices_;
  std::uint32_t sitting_out_;
  std::string host_;
  cluster::Link link_;
  // The frame announced last.
  std::uint32_t frame_ = 0;
};

// What a test changes of a run's request before it starts.
using Configure = std::function<void(RunRequest&)>;

// The coordinator's run of the stage with `samples` samples per pixel, of
// `frames` frames, on a thread of its own, as the test's render node joins
// it, its request changed by `configure`, if set.
class CoordinatorRun {
 public:
  CoordinatorRun(std::uint32_t samples, std::size_t frames,
                 Cluster cluster = Cluster::kNo,
                 const Configure& configure = {}) {
    auto stage = StageRender::Open(StageOf(samples));
    if (!stage.has_value()) {
      ADD_FAILURE() << stage.error().message();
      return;
    }
    Start(*std::move(stage), frames, cluster, configure);
  }

  // A run of `stage`, a run's before, as the constructor above makes one:
  // the same scene, in the same directory.
  CoordinatorRun(std::shared_ptr<StageRender> stage, std::size_t frames,
                 Cluster cluster = Cluster::kNo,
                 const Configure& configure = {}) {
    Start(std::move(stage), frames, cluster, configure);
  }

  // How the run ended, once it has.
  std::expected<RunFigures, core::Error> Result() { return figures_.get(); }

  // The network its render nodes join through, and its clock.
  [[nodiscard]] cluster::InMemoryNetwork& network() { return network_; }
  [[nodiscard]] ManualClock& clock() { return clock_; }
  // The stage, and the directory its products are written in.
  [[nodiscard]] const std::shared_ptr<StageRender>& stage() const {
    return stage_;
  }
  [[nodiscard]] std::filesystem::path directory() const {
    return request_.directory;
  }

 private:
  // Starts the run of `stage`, as the constructors say.
  void Start(std::shared_ptr<StageRender> stage, std::size_t frames,
             Cluster cluster, const Configure& configure) {
    stage_ = std::move(stage);
    const std::filesystem::path out = stage_->directory() / "cluster";
    std::filesystem::create_directories(out);
    request_ = {
        .scene = stage_->scene().string(),
        .settings = {},
        .directory = out.string(),
        .frames = std::vector<std::optional<double>>(frames),
        .display = nullptr,
        .writing = {},
        .frame_ended = {},
        .cluster = cluster,
    };
    for (std::size_t frame = 0; frame < frames; ++frame) {
      request_.frames.at(frame) = static_cast<double>(frame + 1);
    }
    if (configure) {
      configure(request_);
    }
    figures_ = std::async(std::launch::async, [this] {
      return Coordinate(network_, request_, clock_.AsClock());
    });
  }

  std::shared_ptr<StageRender> stage_;
  cluster::InMemoryNetwork network_;
  ManualClock clock_;
  RunRequest request_;
  std::future<std::expected<RunFigures, core::Error>> figures_;
};

}  // namespace umbra::coordinator::scripted

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_COORDINATOR_FAKE_RENDER_NODE_H_
