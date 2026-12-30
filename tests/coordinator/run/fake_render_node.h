// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tools of the tests that run a coordinator node against render nodes
// played by hand.
//
// A real render node sends its messages whenever its render gives them. A test
// of the coordinator node needs more control than that. It needs a render node
// that sends a chosen message at a chosen moment, or stops halfway through one.
// Two classes give that control:
//
// 1. CoordinatorNodeRun runs a real coordinator node
//    (include/umbra/coordinator/run/coordinator_node.h) on a thread of its own.
//    Its stage has one or two products of 2 × 2 pixels, so its films are tiny.
//    Its clock moves only when the test moves it.
// 2. FakeRenderNode is a render node that the test plays by hand. It joins the
//    run over the run's InMemoryNetwork
//    (tests/network/transport/in_memory_transport.h). It renders nothing. It
//    sends each message when the test says so.
//
// The words the tests use. A pass is one sample of every pixel of a product
// (include/umbra/contract/pass/image_tile_counter.h). The coordinator node
// hands a render node a zone, image tiles with the passes left of them
// (include/umbra/contract/pass/zone_feed.h). The render node sends the passes
// back in a partial film, the mean of their samples
// (include/umbra/contract/pass/product_passes.h). The coordinator node folds
// each partial film into its product film, the mean of every pass folded so far
// (include/umbra/contract/film/product_film.h).
//
// Two clocks. The coordinator node's rules, such as how long a silence it
// accepts, go by the clock that the test moves. The messages still go from one
// thread to another, which takes a little real time. So the test waits for them
// in real time, by kPatience and kQuiet.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <initializer_list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "send_film.h"
#include "stage_render.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run::scripted {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;
using ::umbra::render::frontend::session::StageRender;

// How long the test waits, in real time, for a message it expects.
inline constexpr std::chrono::seconds kPatience{20};
// How long the test watches, in real time, to see that no message comes.
inline constexpr std::chrono::milliseconds kQuiet{300};

// A stage of one product of 2 × 2 pixels. The product holds a color of 4
// channels, so its color plane is 16 floats. StageOf sets the samples per
// pixel.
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

// The pixels of the stage's product, and the floats of its color plane.
inline constexpr std::size_t kPixels = 2 * 2;
inline constexpr std::size_t kFloats = kPixels * 4;
// The image tiles of every zone of the stage's product: its whole image, the
// one image tile that its 2 × 2 pixels fit in.
inline constexpr contract::product::Zone kZone{
    .first = base::quantity::ImageTileIndex(0),
    .end = base::quantity::ImageTileIndex(1),
};

// The resolution of a stage, in pixels.
struct Resolution {
  std::uint32_t width = 2;
  std::uint32_t height = 2;
};

// Returns kStage with `samples` samples per pixel, and `products` products,
// 1 or 2, at `resolution`. The second product, "second.exr", sees what the
// first sees.
inline std::string StageOf(std::uint32_t samples, std::uint32_t products = 1,
                           Resolution resolution = {}) {
  std::string usda(kStage);
  const std::string_view anchor = "int2 resolution = (2, 2)";
  usda.replace(usda.find(anchor), anchor.size(),
               std::format("int2 resolution = ({}, {})\n        int "
                           "umbra:samplesPerPixel = {}",
                           resolution.width, resolution.height, samples));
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

// Returns the stage `usda` with umbra:pathGuiding true on its render
// settings, before their `rel products`: a stage whose frames are guided. A
// stage that does not author it renders unguided.
inline std::string WithPathGuiding(std::string usda) {
  const std::string_view anchor = "rel products";
  usda.insert(usda.find(anchor), "bool umbra:pathGuiding = true\n        ");
  return usda;
}

// Returns StageOf(`samples`) with path guiding turned on (WithPathGuiding).
inline std::string GuidedStageOf(std::uint32_t samples) {
  return WithPathGuiding(StageOf(samples));
}

// A clock that moves only when the test moves it.
class ManualClock {
 public:
  // Returns this clock as a network::protocol::Clock. The ManualClock must
  // outlive the network::protocol::Clock, which reads it.
  [[nodiscard]] network::protocol::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::milliseconds(now_.load()));
    };
  }

  // Moves the clock on by `step`.
  void Advance(std::chrono::milliseconds step) { now_ += step.count(); }

 private:
  // The clock's time, in milliseconds since its epoch.
  std::atomic<std::int64_t> now_{0};
};

// A range of passes: its first pass, and the pass after its last. {0, 2} is
// passes 0 and 1.
using Passes = std::pair<std::uint32_t, std::uint32_t>;

// The batch of the passes from `first` up to, and not including, `end`.
inline contract::film::PassBatch BatchOf(std::uint32_t first,
                                         std::uint32_t end) {
  return {
      .first = base::quantity::PassIndex(first),
      .end = base::quantity::PassIndex(end),
  };
}

// The product frame of product number `product` of frame `frame`.
inline network::protocol::ProductFrame ProductFrameOf(
    std::uint32_t frame, std::uint32_t product = 0) {
  return {
      .frame = base::quantity::FrameIndex(frame),
      .product = base::quantity::ProductIndex(product),
  };
}

// The name of the render node's device number `index`, a CPU device.
inline std::string CpuName(std::uint32_t index) {
  return contract::metric::DeviceName(
      base::identity::NumaNode{static_cast<std::int32_t>(index)});
}

// A message the render node receives. It holds the message's kind, kNone
// for no message, and a copy of its payload.
struct Message {
  MessageKind kind = MessageKind::kNone;
  std::vector<std::byte> payload;
};

class CoordinatorNodeRun;

// The render node the test plays. It joins the run of `run`, and renders
// nothing. It runs on host `host`, with `devices` devices, of which the last
// `sitting_out` fit no frame.
//
// The render node sends the partial films the test tells it to. It joins with
// the stage identity that a real render node computes for the run's stage
// (StageRender::Identity), so the coordinator node accepts it. When it reads
// the end of the run (kEnd), it sends its figures of the last frame, as a real
// render node does.
class FakeRenderNode {
 public:
  // Takes the network and the stage identity of `run`. The constructor is
  // defined after CoordinatorNodeRun.
  FakeRenderNode(CoordinatorNodeRun& run, std::uint32_t devices,
                 std::uint32_t sitting_out = 0, std::string host = "render-01");

  // Connects, reads the run, joins, and waits to be accepted. Returns the
  // run, or nothing when a step fails.
  std::optional<network::protocol::RunMessage> Join() {
    auto run = Connect();
    if (!run.has_value() || !Ready()) {
      return std::nullopt;
    }
    return run;
  }

  // Connects and reads the run, as a render node that starts to open its
  // stage does. The render node is then joining. Returns the run, or nothing
  // when a step fails.
  std::optional<network::protocol::RunMessage> Connect() {
    if (!Arrive()) {
      return std::nullopt;
    }
    return ReadRun();
  }

  // Connects, and reads nothing yet. The coordinator node sends the run as
  // it admits the render node. Returns whether the render node connected.
  bool Arrive() {
    auto link = network_->Connect(network::transport::Endpoint{},
                                  base::identity::HostName(host_));
    if (!link.has_value()) {
      ADD_FAILURE() << link.error().message();
      return false;
    }
    link_ = *std::move(link);
    return true;
  }

  // Reads the run, once the render node has arrived. Returns the run, or
  // nothing when it does not come.
  std::optional<network::protocol::RunMessage> ReadRun() {
    const Message run = Next();
    EXPECT_EQ(run.kind, MessageKind::kRun);
    auto read = network::protocol::ReadRun(run.payload);
    if (!read.has_value()) {
      ADD_FAILURE() << "no run";
      return std::nullopt;
    }
    return *std::move(read);
  }

  // Says that the render node, connected, is ready, and waits to be
  // accepted. Returns whether it is.
  bool Ready() {
    if (!identity_.has_value()) {
      ADD_FAILURE() << identity_.error().message();
      return false;
    }
    network::protocol::NodeReady join{.devices = {},
                                      .identity = *identity_,
                                      .load_time = {},
                                      .compile_time = std::nullopt,
                                      .origin = origin_};
    for (std::uint32_t index = 0; index < devices_; ++index) {
      join.devices.push_back({.name = CpuName(index),
                              .kind = kind_,
                              .memory_bytes = base::quantity::Bytes()});
    }
    EXPECT_TRUE(network::protocol::Send(*control(), join).has_value());
    const MessageKind answer = Next().kind;
    EXPECT_EQ(answer, MessageKind::kAccepted);
    return answer == MessageKind::kAccepted;
  }

  // Reads the next frame announced and commits it. Returns the frame's number.
  // The render node waits `slow`, in real time, before it commits, as one whose
  // devices take that long to start does.
  std::uint32_t AwaitFrame(std::chrono::milliseconds slow = {}) {
    const Message frame = Next();
    std::this_thread::sleep_for(slow);
    EXPECT_EQ(frame.kind, MessageKind::kFrame);
    const auto announced = network::protocol::ReadFrame(frame.payload);
    EXPECT_TRUE(announced.has_value());
    const std::uint32_t number =
        announced.has_value() ? announced->frame.Value() : 0;
    frame_ = number;
    guiding_ = announced.has_value()
                   ? announced->guiding
                   : network::protocol::FrameGuiding::kUnguided;
    network::protocol::CommittedFrame committed{
        .frame = base::quantity::FrameIndex(number),
        .devices = {},
        .views = {},
    };
    for (std::uint32_t index = 0; index < devices_; ++index) {
      committed.devices.push_back({
          .fit = index + sitting_out_ < devices_
                     ? network::protocol::DeviceFit::kFits
                     : network::protocol::DeviceFit::kSatOut,
          .held_bytes = base::quantity::Bytes(),
      });
    }
    EXPECT_TRUE(network::protocol::Send(*control(), committed).has_value());
    return number;
  }

  // Asks for passes of frame `frame`, and returns the zone that answers.
  Passes Ask(std::uint32_t frame) {
    AskOnly(frame);
    const contract::film::PassBatch taken = NextZone();
    return {taken.first.Value(), taken.end.Value()};
  }

  // Asks for passes of frame `frame`, and reads no answer.
  void AskOnly(std::uint32_t frame) {
    EXPECT_TRUE(
        network::protocol::Send(*control(),
                                network::protocol::ZoneRequest{
                                    .frame = base::quantity::FrameIndex(frame),
                                })
            .has_value());
  }

  // Returns whether the render node receives no message for kQuiet. The
  // coordinator node's heartbeats do not count.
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
                              ? network::transport::MessageKindName(
                                    received->kind)
                              : "closed");
        return false;
      }
    }
    return true;
  }

  // Returns the next zone the render node receives. An empty zone says
  // that the product has no pass left.
  contract::film::PassBatch NextZone() {
    const Message taken = Next();
    EXPECT_EQ(taken.kind, MessageKind::kZone);
    const auto read = network::protocol::ReadHandedZone(taken.payload);
    EXPECT_TRUE(read.has_value());
    return read.has_value() ? read->passes : contract::film::PassBatch{};
  }

  // Returns the next zone the render node receives, with its product
  // frame.
  network::protocol::HandedZone NextProductZone() {
    const Message taken = Next();
    EXPECT_EQ(taken.kind, MessageKind::kZone);
    const auto read = network::protocol::ReadHandedZone(taken.payload);
    EXPECT_TRUE(read.has_value());
    return read.value_or(network::protocol::HandedZone{
        .product = {},
        .passes = {},
        .film_interval = network::protocol::kFirstFilmInterval,
    });
  }

  // Asks for passes of frame `frame`. Returns the zone that answers, with
  // its product frame.
  network::protocol::HandedZone AskProduct(std::uint32_t frame) {
    AskOnly(frame);
    return NextProductZone();
  }

  // Announces a partial film of frame `frame` that holds passes
  // [first, end). Sends the partial film once the coordinator node grants it.
  void SendFilm(std::uint32_t frame, std::uint32_t first, std::uint32_t end) {
    SendFilm(frame, BatchOf(first, end));
  }

  // Does what SendFilm does, for a partial film that holds `passes`.
  void SendFilm(std::uint32_t frame, contract::film::PassBatch passes) {
    SendFilmOf(frame, passes.size());
  }

  // Does what SendFilm does, for product number `product` of the frame.
  void SendPartialFilm(std::uint32_t frame, std::uint32_t product,
                       std::uint32_t first, std::uint32_t end) {
    SendFilmOf(frame, BatchOf(first, end).size(), product);
  }

  // Announces a partial film of product number `index` of frame `frame`.
  // The partial film holds `passes` passes of each image tile of the render
  // node's zone. Sends it once the coordinator node grants it.
  void SendFilmOf(std::uint32_t frame, base::quantity::PassCount passes,
                  std::uint32_t index = 0) {
    SendZonesFilm(frame, contract::film::ZonePasses(zone_, passes),
                  static_cast<float>(passes.Value()), index);
  }

  // Does what SendFilmOf does, for a partial film that holds `passes`, in
  // any zones. Each pixel counts `count` samples.
  void SendZonesFilm(std::uint32_t frame,
                     const contract::film::ZonePasses& passes, float count,
                     std::uint32_t index = 0) {
    AnnounceFilm(frame, index);
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    SendGrantedFilm(frame, passes, count, index);
  }

  // Sends the partial film of product number `index` of frame `frame` that
  // the coordinator node has granted: its header and its chunks. The partial
  // film holds `passes`, and each pixel counts `count` samples. With
  // `after_header`, calls it between the header and the chunks.
  void SendGrantedFilm(std::uint32_t frame,
                       const contract::film::ZonePasses& passes, float count,
                       std::uint32_t index = 0,
                       const std::function<void()>& after_header = {}) {
    std::vector<float> counts(pixels(), count);
    std::vector<float> means(pixels() * 4, 0.5F);
    const std::array planes = {contract::product::FilmVar{
        .source = contract::product::VarSource::kColor,
        .pixels = means,
        .channels = base::quantity::ChannelCount(4),
    }};
    network::protocol::FilmSender film(ProductFrameOf(frame, index), passes,
                                       tiles_, counts, planes);
    auto sent = film.SendNext(*control());
    EXPECT_TRUE(sent.has_value());
    if (after_header) {
      after_header();
    }
    while (sent.has_value() && !*sent) {
      sent = film.SendNext(*control());
      EXPECT_TRUE(sent.has_value());
    }
  }

  // Announces a partial film of product number `index` of frame `frame`
  // (kFilmReady), and sends neither its header nor its chunks.
  void AnnounceFilm(std::uint32_t frame, std::uint32_t index = 0) {
    EXPECT_TRUE(
        network::protocol::Send(*control(),
                                network::protocol::FilmReady{
                                    .product = ProductFrameOf(frame, index)})
            .has_value());
  }

  // Does what SendZonesFilm does, with two pauses: it calls `pause` once the
  // coordinator node has granted the partial film, sends the header, calls
  // `pause` again, and sends the chunks.
  void SendZonesFilmSlowly(std::uint32_t frame,
                           const contract::film::ZonePasses& passes,
                           float count, const std::function<void()>& pause) {
    AnnounceFilm(frame);
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    pause();
    SendGrantedFilm(frame, passes, count, 0, pause);
  }

  // Sets the resolution of the stage's product, 2 × 2 pixels unless the
  // test's stage has another. The render node's films hold the pixels of
  // the image tiles of their zones, as the coordinator node numbers them
  // over that resolution.
  void SetResolution(Resolution resolution) {
    tiles_ = ImageTilesOf(resolution);
  }

  // Announces a partial film of frame `frame` that holds passes
  // [first, end), and makes it cost the coordinator node `cost`. The cost runs
  // from the grant to the fold. The function works in three steps:
  //
  // 1. It waits for the coordinator node's grant.
  // 2. It moves `clock`, the coordinator node's clock, on by `cost`. It sends a
  //    heartbeat every 2 s of the clock, so the coordinator node does not find
  //    the render node silent.
  // 3. It sends the partial film.
  void SendFilmCosting(std::uint32_t frame, std::uint32_t first,
                       std::uint32_t end, ManualClock& clock,
                       std::chrono::milliseconds cost) {
    SendFilmCosting(frame, BatchOf(first, end), clock, cost);
  }

  // Does what SendFilmCosting does, for a partial film that holds `passes`.
  void SendFilmCosting(std::uint32_t frame, contract::film::PassBatch passes,
                       ManualClock& clock, std::chrono::milliseconds cost) {
    const network::protocol::ProductFrame product = ProductFrameOf(frame);
    EXPECT_TRUE(
        network::protocol::Send(
            *control(), network::protocol::FilmReady{.product = product})
            .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    constexpr std::chrono::milliseconds kBeat{2000};
    for (std::chrono::milliseconds left = cost; left.count() > 0;
         left -= kBeat) {
      clock.Advance(std::min(left, kBeat));
      Beat(frame);
    }
    std::vector<float> counts(pixels(),
                              static_cast<float>(passes.size().Value()));
    std::vector<float> means(pixels() * 4, 0.5F);
    const std::array planes = {contract::product::FilmVar{
        .source = contract::product::VarSource::kColor,
        .pixels = means,
        .channels = base::quantity::ChannelCount(4),
    }};
    EXPECT_TRUE(network::protocol::SendFilm(
                    *control(), product,
                    contract::film::ZonePasses(zone_, passes.size()), tiles_,
                    {.counts = counts, .vars = planes})
                    .has_value());
  }

  // Announces a partial film of frame `frame` that holds passes
  // [first, end). Once the coordinator node grants it, sends only its header.
  // The partial film stays cut short, as when a render node is lost.
  void SendFilmHead(std::uint32_t frame, std::uint32_t first,
                    std::uint32_t end) {
    const network::protocol::ProductFrame product = ProductFrameOf(frame);
    const base::quantity::PassCount passes = BatchOf(first, end).size();
    EXPECT_TRUE(
        network::protocol::Send(
            *control(), network::protocol::FilmReady{.product = product})
            .has_value());
    EXPECT_EQ(Next().kind, MessageKind::kFilmSend);
    std::vector<float> counts(pixels(), static_cast<float>(passes.Value()));
    std::vector<float> means(pixels() * 4, 0.5F);
    const std::array planes = {contract::product::FilmVar{
        .source = contract::product::VarSource::kColor,
        .pixels = means,
        .channels = base::quantity::ChannelCount(4),
    }};
    network::protocol::FilmSender film(
        product, contract::film::ZonePasses(zone_, passes), tiles_, counts,
        planes);
    EXPECT_TRUE(film.SendNext(*control()).has_value());
  }

  // Joins as the coordinator node's own render node, the one that `umbra
  // render` forks, which learns the guiding fields. Call it before Join.
  void BeOwn() { origin_ = network::protocol::NodeOrigin::kForked; }

  // Whether the frame AwaitFrame took is guided, as its announcement said.
  [[nodiscard]] network::protocol::FrameGuiding guiding() const {
    return guiding_;
  }

  // The next kLearn. Fails the test, and returns none, when another message
  // comes, or none does.
  std::optional<network::protocol::LearnRound> AwaitLearn() {
    const Message learn = Next();
    EXPECT_EQ(learn.kind, MessageKind::kLearn);
    auto read = network::protocol::ReadLearn(learn.payload);
    if (!read.has_value()) {
      ADD_FAILURE() << "no round";
      return std::nullopt;
    }
    return *std::move(read);
  }

  // The next field, from its kField chunks. Fails the test, and returns
  // none, when another message comes first, or none does.
  std::optional<network::protocol::FieldMessage> AwaitField() {
    network::protocol::FieldAssembly assembly;
    while (true) {
      const Message chunk = Next();
      EXPECT_EQ(chunk.kind, MessageKind::kField);
      auto read = network::protocol::ReadField(chunk.payload);
      if (chunk.kind != MessageKind::kField || !read.has_value()) {
        ADD_FAILURE() << "no field";
        return std::nullopt;
      }
      auto added = assembly.Add(*std::move(read));
      if (!added.has_value()) {
        ADD_FAILURE() << added.error().message();
        return std::nullopt;
      }
      if (added->has_value()) {
        return **std::move(added);
      }
    }
  }

  // Sends `samples` of round `round` of frame `frame` in one chunk, which
  // says that more of the round's samples follow.
  void SendSomeSamples(std::uint32_t frame, std::uint32_t round,
                       std::span<const contract::pass::LightSample> samples) {
    EXPECT_TRUE(
        network::protocol::Send(*control(),
                                network::protocol::SampleChunk{
                                    .frame = base::quantity::FrameIndex(frame),
                                    .round = contract::pass::RoundIndex(round),
                                    .traced = base::quantity::PassCount(1),
                                    .part = network::protocol::ChunkPart::kMore,
                                    .samples = {samples.begin(), samples.end()},
                                })
            .has_value());
  }

  // Sends `samples` of round `round` of frame `frame`, in chunks, the last
  // one saying that the round is traced.
  void SendSamples(std::uint32_t frame, std::uint32_t round,
                   std::span<const contract::pass::LightSample> samples) {
    constexpr std::size_t kPerChunk = network::protocol::kSampleChunkBytes /
                                      network::protocol::kLightSampleBytes;
    for (std::size_t first = 0; first == 0 || first < samples.size();
         first += kPerChunk) {
      const auto part =
          samples.subspan(first, std::min(kPerChunk, samples.size() - first));
      EXPECT_TRUE(network::protocol::Send(
                      *control(),
                      network::protocol::SampleChunk{
                          .frame = base::quantity::FrameIndex(frame),
                          .round = contract::pass::RoundIndex(round),
                          .traced = base::quantity::PassCount(4),
                          .part = first + part.size() == samples.size()
                                      ? network::protocol::ChunkPart::kLast
                                      : network::protocol::ChunkPart::kMore,
                          .samples = {part.begin(), part.end()},
                      })
                      .has_value());
    }
  }

  // Sends a heartbeat of frame `frame`, with no pass finished.
  void Beat(std::uint32_t frame) { BeatWith(frame, {}); }

  // Sends a heartbeat of frame `frame`, with no pass finished, and with
  // `devices`, the live figures of the render node's devices in order.
  void BeatWith(std::uint32_t frame,
                std::vector<base::machine::LiveFigures> devices) {
    EXPECT_TRUE(TryBeatWith(frame, std::move(devices)));
  }

  // Sends a heartbeat as Beat does, and returns whether the send succeeds.
  // It fails once the coordinator node has closed the connection.
  bool TryBeat(std::uint32_t frame) { return TryBeatWith(frame, {}); }

  // Sends a heartbeat as BeatWith does, and returns whether the send
  // succeeds.
  bool TryBeatWith(std::uint32_t frame,
                   std::vector<base::machine::LiveFigures> devices) {
    return network::protocol::Send(
               *control(),
               network::protocol::NodeHeartbeat{
                   .frame = base::quantity::FrameIndex(frame),
                   .finished = {base::quantity::ImageTilePassTotal(0)},
                   .devices = std::move(devices),
                   .sampled_disk = std::nullopt,
                   .sampled_network = std::nullopt,
                   .compiling = std::nullopt,
               })
        .has_value();
  }

  // Leaves the run as it was asked to, for `reason`.
  void Leave(const std::string& reason) {
    EXPECT_TRUE(network::protocol::Send(
                    *control(),
                    network::protocol::NodeBye{
                        .cause = network::protocol::LeaveCause::kAsked,
                        .reason = reason,
                        .message = {},
                        .figures = {}})
                    .has_value());
  }

  // Leaves the run for a problem, `reason`, with `message` as the error, if
  // any.
  void LeaveForAProblem(const std::string& reason,
                        const std::string& message = {}) {
    EXPECT_TRUE(network::protocol::Send(
                    *control(),
                    network::protocol::NodeBye{
                        .cause = network::protocol::LeaveCause::kProblem,
                        .reason = reason,
                        .message = message,
                        .figures = {}})
                    .has_value());
  }

  // Leaves the run, since its devices are of the other kind than the run's, as
  // `reason` says.
  void LeaveForTheOtherKind(const std::string& reason) {
    EXPECT_TRUE(network::protocol::Send(
                    *control(),
                    network::protocol::NodeBye{
                        .cause = network::protocol::LeaveCause::kOtherKind,
                        .reason = reason,
                        .message = {},
                        .figures = {}})
                    .has_value());
  }

  // Says that a device failed, and lost the last `passes` passes it held of
  // each image tile of the render node's zone, of frame `frame`'s first
  // product (kPassesLost). The device had finished `finished` passes of them,
  // of each image tile of the zone.
  void Lose(std::uint32_t frame, base::quantity::PassCount passes,
            std::uint32_t finished) {
    EXPECT_TRUE(network::protocol::Send(
                    *control(),
                    network::protocol::PassesLost{
                        .product = ProductFrameOf(frame, 0),
                        .passes = contract::film::ZonePasses(zone_, passes),
                        .finished = base::quantity::ImageTilePassTotal(
                            std::uint64_t{finished} * zone_.size().Value()),
                    })
                    .has_value());
  }

  // Closes the connection, as a render node that vanishes does.
  void Vanish() { control()->Close(); }

  // Sends a message of `kind` with `payload`, unchanged. The message does
  // not decode when `payload` is not what the kind lays out.
  void SendRaw(MessageKind kind, std::span<const std::byte> payload) {
    EXPECT_TRUE(control()->Send(kind, payload).has_value());
  }

  // Sends a chunk of `floats` floats of a partial film of frame `frame`'s first
  // product. The chunk may hold more floats than the partial film still lacks.
  //
  // FilmSender never sends more than its film holds, and always ends a chunk on
  // a whole pixel. So this function lays out the chunk itself, as
  // src/network/protocol/protocol.cc does: the product frame's two numbers,
  // then the floats' bytes.
  void SendChunk(std::uint32_t frame, std::size_t floats) {
    const std::uint32_t product = 0;
    std::vector<std::byte> payload;
    const auto put = [&payload](std::span<const std::byte> bytes) {
      payload.insert(payload.end(), bytes.begin(), bytes.end());
    };
    put(std::as_bytes(std::span(&frame, 1)));
    put(std::as_bytes(std::span(&product, 1)));
    const std::vector<float> means(floats, 0.5F);
    put(std::as_bytes(std::span(means)));
    SendRaw(MessageKind::kFilmChunk, payload);
  }

  // Sends the render node's figures of frame `frame`. The figures name its
  // devices, and say that none renders a pass. Returns whether the send
  // succeeds.
  bool SendFigures(std::uint32_t frame) {
    network::protocol::RenderNodeFigures figures;
    figures.frame = base::quantity::FrameIndex(frame);
    for (std::uint32_t index = 0; index < devices_; ++index) {
      figures.devices.push_back({
          .name = CpuName(index),
          .fit = index + sitting_out_ < devices_
                     ? contract::metric::CommitFit::kFits
                     : contract::metric::CommitFit::kSatOut,
          .commit = {},
          .products = {},
          .waiting = {},
      });
    }
    return network::protocol::Send(*control(), figures).has_value();
  }

  // Waits for the next message, a heartbeat or any other, and returns it.
  // Returns a message of kind kNone once the connection is closed, or when none
  // comes within `patience`.
  Message NextAny(std::chrono::milliseconds patience = kPatience) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < patience) {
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

  // Waits for the next message that is not a heartbeat, and returns it.
  // Returns a message of kind kNone once the connection is closed.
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
  // Returns a copy of `received`. When `received` is the end of the run, the
  // render node first sends its figures of the last frame, as a real render
  // node does. That send may fail, since the coordinator node of a cancelled
  // run waits for no figures.
  Message Received(const network::transport::Received& received) {
    Message message{
        .kind = received.kind,
        .payload = {received.payload.begin(), received.payload.end()},
    };
    if (message.kind == MessageKind::kEnd) {
      static_cast<void>(SendFigures(frame_));
    }
    if (message.kind == MessageKind::kZone) {
      const auto taken = network::protocol::ReadHandedZone(message.payload);
      if (taken.has_value() && !taken->passes.IsEmpty()) {
        zone_ = taken->zone;
      }
    }
    return message;
  }

  // The connection that carries every message of the test.
  [[nodiscard]] network::transport::Connection* control() {
    return link_.control.get();
  }

  // The run's network, which outlives the render node.
  network::transport::InMemoryNetwork* network_;
  // How the render node joins: as the coordinator node's own, or not.
  network::protocol::NodeOrigin origin_ =
      network::protocol::NodeOrigin::kJoined;
  // Whether the frame AwaitFrame took last is guided.
  network::protocol::FrameGuiding guiding_ =
      network::protocol::FrameGuiding::kUnguided;
  // The stage identity the render node joins with.
  std::expected<contract::provenance::StageIdentity, base::core::Error>
      identity_;
  // The kind of its devices: the run's.
  contract::metric::DeviceKind kind_;
  // The number of devices the render node reports.
  std::uint32_t devices_;
  // How many of the last devices sit out every frame.
  std::uint32_t sitting_out_;
  // The host name the render node gives as it connects.
  std::string host_;
  // The connection to the coordinator node, once the render node connects.
  network::transport::Link link_;
  // The number of the last frame announced that the render node read.
  std::uint32_t frame_ = 0;
  // The image tiles of the last zone that the render node read, or kZone
  // before any. Its films and losses name their passes in it.
  contract::product::Zone zone_ = kZone;
  // The image tiles of a product of `resolution`, whose data window is its
  // whole image, in the default image tile order.
  static contract::film::FilmImageTiles ImageTilesOf(Resolution resolution) {
    return {{.first = {0, 0},
             .end = {static_cast<std::int32_t>(resolution.width),
                     static_cast<std::int32_t>(resolution.height)}},
            contract::product::ImageTileOrder::kHilbert};
  }

  // The pixels of the stage's product.
  [[nodiscard]] std::size_t pixels() const {
    return static_cast<std::size_t>(tiles_.pixels().Value());
  }

  // The image tiles of the stage's product (SetResolution).
  contract::film::FilmImageTiles tiles_ = ImageTilesOf(Resolution{});
};

// The passes of `folded`, which holds one zone. Fails the test when it holds
// another number of zones.
inline base::quantity::PassCount OneZone(
    const contract::film::ZonePasses& folded) {
  if (folded.zones().size() != 1) {
    ADD_FAILURE() << folded.zones().size() << " zones, not one";
    return {};
  }
  return folded.zones().front().passes;
}

// Changes a run's request before the run starts.
using Configure = std::function<void(RunRequest&)>;

// A coordinator node's run on a thread of its own. The run renders `frames`
// frames of a stage with `samples` samples per pixel. `configure`, if set,
// changes the run's request. The test's render nodes join the run.
class CoordinatorNodeRun {
 public:
  // A run of a stage of one product, which the run opens.
  CoordinatorNodeRun(std::uint32_t samples, std::size_t frames,
                     Cluster cluster = Cluster::kNo,
                     const Configure& configure = {})
      : CoordinatorNodeRun(StageOf(samples), frames, cluster, configure) {}

  // A run of the stage whose text is `usda`, such as GuidedStageOf's, which
  // the run opens.
  CoordinatorNodeRun(const std::string& usda, std::size_t frames,
                     Cluster cluster = Cluster::kNo,
                     const Configure& configure = {}) {
    auto stage = StageRender::Open(usda);
    if (!stage.has_value()) {
      ADD_FAILURE() << stage.error().message();
      return;
    }
    Start(*std::move(stage), frames, cluster, configure);
  }

  // A run of `stage`, which the test has opened. Two runs of one stage have the
  // same scene, in the same directory, as a run and the run that resumes it do.
  CoordinatorNodeRun(std::shared_ptr<StageRender> stage, std::size_t frames,
                     Cluster cluster = Cluster::kNo,
                     const Configure& configure = {}) {
    Start(std::move(stage), frames, cluster, configure);
  }

  // Waits for the run to end, and returns how it ends.
  std::expected<RunFigures, base::core::Error> Result() {
    return figures_.get();
  }

  // Makes the run's listener fail with an error whose message is "accept:
  // invalid argument". No render node joins the run after that. Those that are
  // connected stay.
  void FailListener() {
    network_.FailAccept(base::core::Error(base::core::ErrorCode::kUnavailable,
                                          "accept: invalid argument"));
  }

  // Waits at most `wait` for the run to end. Returns whether it ended.
  bool EndsWithin(std::chrono::milliseconds wait) {
    return figures_.wait_for(wait) == std::future_status::ready;
  }

  // The network that the run's render nodes join through.
  [[nodiscard]] network::transport::InMemoryNetwork& network() {
    return network_;
  }
  // The stage identity that a render node computes for the run's stage. The
  // render nodes the test plays join with it.
  [[nodiscard]] const std::expected<contract::provenance::StageIdentity,
                                    base::core::Error>&
  identity() const {
    return identity_;
  }
  // The coordinator node's clock, which the test steps.
  [[nodiscard]] ManualClock& clock() { return clock_; }
  // The stage, and the directory the run writes its products in.
  [[nodiscard]] const std::shared_ptr<StageRender>& stage() const {
    return stage_;
  }
  [[nodiscard]] std::filesystem::path directory() const {
    return request_.directory;
  }
  // The kind of the devices of the run, and of its render nodes.
  [[nodiscard]] contract::metric::DeviceKind kind() const {
    return request_.kind;
  }

 private:
  // Starts the run of `stage`, as the constructors describe.
  void Start(std::shared_ptr<StageRender> stage, std::size_t frames,
             Cluster cluster, const Configure& configure) {
    stage_ = std::move(stage);
    identity_ = stage_->Identity();
    const std::filesystem::path out = stage_->directory() / "cluster";
    std::filesystem::create_directories(out);
    request_ = {
        .scene = stage_->scene().string(),
        .settings = {},
        .idle_gpus = {},
        .directory = out.string(),
        .time_codes =
            std::vector<std::optional<base::quantity::TimeCode>>(frames),
        .display = nullptr,
        .writing = {},
        .frame_ended = {},
        .cluster = cluster,
    };
    // A run on CPU devices: the coordinator node hands out zones sized by
    // each render node's rate, each with all the passes left of its image
    // tiles.
    request_.kind = contract::metric::DeviceKind::kCpu;
    for (std::size_t frame = 0; frame < frames; ++frame) {
      request_.time_codes.at(frame) =
          base::quantity::TimeCode(static_cast<double>(frame + 1));
    }
    if (configure) {
      configure(request_);
    }
    figures_ = std::async(std::launch::async, [this] {
      return Coordinate(network_, request_, clock_.AsClock());
    });
  }

  // The stage the run renders.
  std::shared_ptr<StageRender> stage_;
  // See identity(). It holds an error until the run starts.
  std::expected<contract::provenance::StageIdentity, base::core::Error>
      identity_ = std::unexpected(
          base::core::Error(base::core::ErrorCode::kInternal, "no run"));
  // See network().
  network::transport::InMemoryNetwork network_;
  // See clock().
  ManualClock clock_;
  // The run's request, which the coordinator node reads while it runs.
  RunRequest request_;
  // How the run ends, once the coordinator node's thread returns.
  std::future<std::expected<RunFigures, base::core::Error>> figures_;
};

inline FakeRenderNode::FakeRenderNode(CoordinatorNodeRun& run,
                                      std::uint32_t devices,
                                      std::uint32_t sitting_out,
                                      std::string host)
    : network_(&run.network()),
      identity_(run.identity()),
      kind_(run.kind()),
      devices_(devices),
      sitting_out_(sitting_out),
      host_(std::move(host)) {}

// A run whose image is one row of `image_tiles` image tiles of 16 × 16
// pixels, so that its zones hold several image tiles. The run renders `frames`
// frames of `products` products of `samples` samples per pixel, on devices of
// kind `kind`. Returns none, and fails the test, when the stage does not open.
inline std::unique_ptr<CoordinatorNodeRun> RowRun(
    std::uint32_t samples, std::uint32_t image_tiles,
    contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu,
    std::size_t frames = 1, std::uint32_t products = 1) {
  const Resolution row{.width = image_tiles * 16, .height = 16};
  auto stage = StageRender::Open(StageOf(samples, products, row));
  if (!stage.has_value()) {
    ADD_FAILURE() << stage.error().message();
    return nullptr;
  }
  return std::make_unique<CoordinatorNodeRun>(
      *std::move(stage), frames, Cluster::kNo,
      [kind](RunRequest& request) { request.kind = kind; });
}

// A render node of `run`, of one device, on `host`, that renders a row of
// `image_tiles` image tiles, and has joined the run's first frame.
inline std::unique_ptr<FakeRenderNode> RowNode(CoordinatorNodeRun& run,
                                               std::uint32_t image_tiles,
                                               std::string host) {
  auto node = std::make_unique<FakeRenderNode>(run, 1, 0, std::move(host));
  node->SetResolution({.width = image_tiles * 16, .height = 16});
  EXPECT_TRUE(node->Join().has_value());
  EXPECT_EQ(node->AwaitFrame(), 0U);
  return node;
}

// How long BeatFor pauses, in real time, at each second of the clock. Two
// things of the coordinator node go by real time, and must keep up with the
// clock:
//
// - It looks at its render nodes every millisecond when it is idle.
// - It looks every 100 ms whether its sends move, and loses a render node when
//   they do not for 5 s of the clock. So the clock must move much less than 5 s
//   between two of these looks.
inline constexpr std::chrono::milliseconds kLook{40};

// Whether a heartbeat of BeatFor must reach the coordinator node.
enum class Heartbeats : std::uint8_t {
  // Each one must. The test fails otherwise.
  kMustArrive,
  // One may find its connection closed: the coordinator node loses the render
  // node, or ends the run, while the clock moves.
  kMayFail,
};

// Moves the clock of `run` on by `seconds`, one second at a time. Each render
// node of `nodes` sends a heartbeat at each second, so the coordinator node
// finds none silent. A short pause in real time after each second lets the
// coordinator node look at its render nodes before the clock moves again.
// `heartbeats` says whether a heartbeat may find its connection closed.
inline void BeatFor(CoordinatorNodeRun& run, std::chrono::seconds seconds,
                    std::initializer_list<FakeRenderNode*> nodes,
                    Heartbeats heartbeats = Heartbeats::kMustArrive) {
  for (std::int64_t second = 0; second < seconds.count(); ++second) {
    run.clock().Advance(std::chrono::seconds(1));
    for (FakeRenderNode* const node : nodes) {
      const bool sent = node->TryBeat(0);
      EXPECT_TRUE(sent || heartbeats == Heartbeats::kMayFail);
    }
    std::this_thread::sleep_for(kLook);
  }
}

// The image tiles [first, end) of a zone, in a form a test can compare.
using ImageTiles = std::pair<std::uint32_t, std::uint32_t>;

// Returns the image tiles of the zone of `taken`.
inline ImageTiles TilesOf(const network::protocol::HandedZone& taken) {
  return {taken.zone.first.Value(), taken.zone.end.Value()};
}

// Returns the passes of `taken`.
inline Passes PassesOf(const network::protocol::HandedZone& taken) {
  return {taken.passes.first.Value(), taken.passes.end.Value()};
}

// The passes [first, end) of the image tiles [first_tile, end_tile): end −
// first passes of each.
inline contract::film::ZonePasses TilePasses(std::uint32_t first_tile,
                                             std::uint32_t end_tile,
                                             std::uint32_t first,
                                             std::uint32_t end) {
  return {{.first = base::quantity::ImageTileIndex(first_tile),
           .end = base::quantity::ImageTileIndex(end_tile)},
          BatchOf(first, end).size()};
}

}  // namespace umbra::coordinator::run::scripted

UMBRA_ASSUME_NONNULL_END
