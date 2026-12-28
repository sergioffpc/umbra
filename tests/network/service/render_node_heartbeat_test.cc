// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the heartbeats of a render node
// (include/umbra/network/service/render_node.h). Every second of its clock, a
// render node tells the coordinator node that it is alive. Once it is ready, it
// also tells how many passes its devices have finished of each product of the
// frame, counted from the frame's start. So the coordinator node's progress
// moves between two partial films. While its devices compile their programs,
// it tells since when, so the coordinator node shows the compile.
//
// The test plays the coordinator node. The render node's stage renders nothing.
// Its one device takes the passes of the first product from its feed, batch by
// batch, as a device's loop does.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// The product frame of product number `product` of frame `frame`.
protocol::ProductFrame ProductFrameOf(std::uint32_t frame,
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

// The number of passes of the frame's one product.
constexpr std::uint32_t kPasses = 4;

// A clock that moves on by one second at each read. So the heartbeat's
// thread finds a beat due each time it looks.
class SteppedClock {
 public:
  // Returns this clock as a Clock. This clock outlives the Clock.
  [[nodiscard]] protocol::Clock AsClock() {
    return [this] {
      return std::chrono::steady_clock::time_point(
          std::chrono::seconds(steps_.fetch_add(1)));
    };
  }

 private:
  // The number of reads so far, which is the seconds since its epoch.
  std::atomic<std::int64_t> steps_{0};
};

// A stage of one product, /beauty, that renders nothing. Its device takes
// every image tile of the product from the feed that its sync took, and
// renders it at once, until the feed ends.
class TakingStage final : public NodeStage {
 public:
  explicit TakingStage(contract::pass::ProductPasses& passes)
      : passes_(&passes) {}

  std::expected<contract::provenance::StageIdentity, base::core::Error>
  Identity() const override {
    return contract::provenance::StageIdentity{};
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex /*number*/,
      std::optional<base::quantity::TimeCode> /*time_code*/) override {
    feed_ = passes_->FeedOf(base::quantity::ProductIndex(0));
    return std::vector<std::string>{"/beauty"};
  }

  std::expected<std::vector<protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    return std::vector<protocol::DeviceCommit>{{}};
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    if (feed_ == nullptr) {
      return std::unexpected(
          base::core::Error(base::core::ErrorCode::kInternal, "no feed"));
    }
    contract::pass::ImageTileCounter counter(
        base::quantity::SampleCount(kPasses), *feed_);
    // The image is one image tile.
    const contract::product::Zone image{
        .first = base::quantity::ImageTileIndex(0),
        .end = base::quantity::ImageTileIndex(1),
    };
    NoIdle idle;
    for (contract::pass::TakenZone zone = counter.TakeZone(image, {}, idle);
         !zone.IsEmpty(); zone = counter.TakeZone(image, {}, idle)) {
      counter.Rendered(zone, image.size());
    }
    return {};
  }

 private:
  // A device that hands nothing over before it waits.
  class NoIdle final : public contract::pass::FeedIdle {
   public:
    void BeforeWait() override {}
  };

  contract::pass::ProductPasses* passes_;
  // The feed of the product synced last; null before the first sync.
  contract::pass::PassFeed* UMBRA_NULLABLE feed_ = nullptr;
};

// A TakingStage whose devices compile their programs before the first frame.
// The compile waits for the test, and then says it took 8.125 s.
class CompilingStage final : public NodeStage {
 public:
  CompilingStage(contract::pass::ProductPasses& passes,
                 std::shared_future<void> compiled)
      : taking_(passes), compiled_(std::move(compiled)) {}

  std::expected<contract::provenance::StageIdentity, base::core::Error>
  Identity() const override {
    return taking_.Identity();
  }

  std::optional<contract::metric::PhaseTime> CompilePrograms() override {
    compiled_.wait();
    return contract::metric::PhaseTime(8.125);
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code) override {
    return taking_.SyncFrame(number, time_code);
  }

  std::expected<std::vector<protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    return taking_.CommitFrame();
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    return taking_.FinishFrame();
  }

 private:
  TakingStage taking_;
  // Ready once the test lets the compile end.
  std::shared_future<void> compiled_;
};

// Returns the next message on `connection` within 10 s. It returns kNone
// when no message comes, or when the connection closes.
transport::Received Next(transport::Connection& connection) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    auto received = connection.Receive(std::chrono::milliseconds(10));
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      break;
    }
    if (received->status == ReceiveStatus::kMessage) {
      return *received;
    }
  }
  ADD_FAILURE() << "no message";
  return {};
}

// A render node beats from the run on, while its stage still opens. The
// stage's opening waits for the test. Meanwhile the coordinator node hears
// three heartbeats, each with nothing of a frame, a pass or a device. The
// render node says it is ready only once its stage is open.
TEST(RenderNodeHeartbeatTest, BeatsWhileItsStageOpens) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link{
      .render_node = base::identity::RenderNodeId{1},
      .peer = {},
      .host = base::identity::HostName("render-01"),
      .control = std::move(pair.render_node),
  };
  SteppedClock clock;
  std::promise<void> open;
  RunEnd end = RunEnd::kFailed;
  std::thread serving([&] {
    end = ServeRun(
        link,
        {.devices = {{.name = "cpu0",
                      .kind = contract::metric::DeviceKind::kCpu,
                      .memory_bytes = base::quantity::Bytes()}}},
        [&open](const protocol::RunMessage& /*run*/,
                contract::pass::ProductPasses& passes)
            -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
          open.get_future().wait();
          return std::make_unique<TakingStage>(passes);
        },
        clock.AsClock());
  });
  transport::Connection& coordinator_node = *pair.coordinator_node;
  EXPECT_TRUE(
      protocol::Send(
          coordinator_node,
          protocol::RunMessage{.scene = "scene.usda",
                               .settings = "/Render/final",
                               .time_codes = {std::nullopt},
                               .current_frame = base::quantity::FrameIndex(0)})
          .has_value());

  int bare = 0;
  for (int beat = 0; beat < 3; ++beat) {
    const transport::Received received = Next(coordinator_node);
    EXPECT_EQ(received.kind, MessageKind::kHeartbeat)
        << transport::MessageKindName(received.kind);
    const auto heartbeat = protocol::ReadHeartbeat(received.payload);
    if (received.kind == MessageKind::kHeartbeat && heartbeat.has_value() &&
        heartbeat->frame == base::quantity::FrameIndex(0) &&
        heartbeat->finished.empty() && heartbeat->devices.empty()) {
      ++bare;
    }
  }
  EXPECT_EQ(bare, 3);

  open.set_value();
  transport::Received received = Next(coordinator_node);
  while (received.kind == MessageKind::kHeartbeat) {
    received = Next(coordinator_node);
  }
  EXPECT_EQ(received.kind, MessageKind::kReady)
      << transport::MessageKindName(received.kind);
  coordinator_node.Close();
  serving.join();
  EXPECT_EQ(end, RunEnd::kCoordinatorNodeLost);
}

// A render node's heartbeats name its GPUs, and say how long they have compiled
// their programs, while they do, so the coordinator node can show the compile.
// The compile waits for the test. Meanwhile the coordinator node hears
// heartbeats whose compile grows, by the second of the stepped clock. Once the
// compile ends, the render node says it is ready, with the time the stage gave.
TEST(RenderNodeHeartbeatTest, SaysHowLongItsDevicesHaveCompiled) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link{
      .render_node = base::identity::RenderNodeId{1},
      .peer = {},
      .host = base::identity::HostName("render-01"),
      .control = std::move(pair.render_node),
  };
  SteppedClock clock;
  std::promise<void> compile;
  const std::shared_future<void> compiled = compile.get_future().share();
  std::thread serving([&] {
    static_cast<void>(ServeRun(
        link,
        {.devices = {{.name = "gpu0",
                      .kind = contract::metric::DeviceKind::kGpu,
                      .memory_bytes = base::quantity::Bytes()}}},
        [&compiled](const protocol::RunMessage& /*run*/,
                    contract::pass::ProductPasses& passes)
            -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
          return std::make_unique<CompilingStage>(passes, compiled);
        },
        clock.AsClock()));
  });
  transport::Connection& coordinator_node = *pair.coordinator_node;
  EXPECT_TRUE(
      protocol::Send(
          coordinator_node,
          protocol::RunMessage{.scene = "scene.usda",
                               .settings = "/Render/final",
                               .kind = contract::metric::DeviceKind::kGpu,
                               .time_codes = {std::nullopt},
                               .current_frame = base::quantity::FrameIndex(0)})
          .has_value());

  std::vector<std::chrono::nanoseconds> compiling;
  for (int message = 0; message < 50 && compiling.size() < 3; ++message) {
    const transport::Received received = Next(coordinator_node);
    ASSERT_EQ(received.kind, MessageKind::kHeartbeat)
        << transport::MessageKindName(received.kind);
    const auto heartbeat = protocol::ReadHeartbeat(received.payload);
    ASSERT_TRUE(heartbeat.has_value()) << heartbeat.error().message();
    if (heartbeat->compiling.has_value()) {
      EXPECT_EQ(heartbeat->compiling->devices,
                std::vector<std::string>{"gpu0"});
      compiling.push_back(heartbeat->compiling->time);
    }
  }
  ASSERT_EQ(compiling.size(), 3U);
  EXPECT_TRUE(std::ranges::is_sorted(compiling));
  EXPECT_LT(compiling.front(), compiling.back());

  compile.set_value();
  transport::Received received = Next(coordinator_node);
  while (received.kind == MessageKind::kHeartbeat) {
    received = Next(coordinator_node);
  }
  ASSERT_EQ(received.kind, MessageKind::kReady)
      << transport::MessageKindName(received.kind);
  const auto ready = protocol::ReadReady(received.payload);
  ASSERT_TRUE(ready.has_value()) << ready.error().message();
  EXPECT_EQ(ready->compile_time, std::chrono::nanoseconds(8'125'000'000));
  coordinator_node.Close();
  serving.join();
}

// A heartbeat says the passes that the devices have finished so far. The
// render node gets all 4 passes of its product in one zone. The counts
// it sends never fall, and the last one holds all 4 passes.
TEST(RenderNodeHeartbeatTest, SaysThePassesItsDevicesFinishedCumulative) {
  transport::ConnectionPair pair = transport::MakeConnectionPair();
  transport::Link link{
      .render_node = base::identity::RenderNodeId{1},
      .peer = {},
      .host = base::identity::HostName("render-01"),
      .control = std::move(pair.render_node),
  };
  SteppedClock clock;
  RunEnd end = RunEnd::kCoordinatorNodeLost;
  std::thread serving([&] {
    end = ServeRun(
        link,
        {.devices = {{.name = "cpu0",
                      .kind = contract::metric::DeviceKind::kCpu,
                      .memory_bytes = base::quantity::Bytes()}}},
        [](const protocol::RunMessage& /*run*/,
           contract::pass::ProductPasses& passes)
            -> std::expected<std::unique_ptr<NodeStage>, base::core::Error> {
          return std::make_unique<TakingStage>(passes);
        },
        clock.AsClock());
  });
  transport::Connection& coordinator_node = *pair.coordinator_node;
  ASSERT_TRUE(
      protocol::Send(
          coordinator_node,
          protocol::RunMessage{.scene = "scene.usda",
                               .settings = "/Render/final",
                               .time_codes = {std::nullopt},
                               .current_frame = base::quantity::FrameIndex(0)})
          .has_value());

  // The coordinator node accepts the render node's join and announces the
  // frame. At the first zone request, the coordinator node sends every pass of
  // the product in one zone. Then it sends the empty zone that ends the
  // feed.
  std::vector<std::uint64_t> heard;
  bool joined = false;
  bool handed = false;
  while (heard.empty() || heard.back() < kPasses) {
    const transport::Received received = Next(coordinator_node);
    if (received.kind == MessageKind::kNone) {
      break;
    }
    if (received.kind == MessageKind::kReady && !joined) {
      joined = true;
      ASSERT_TRUE(
          coordinator_node.Send(MessageKind::kAccepted, {}).has_value());
      ASSERT_TRUE(protocol::Send(coordinator_node,
                                 protocol::FrameAnnouncement{
                                     .frame = base::quantity::FrameIndex(0),
                                     .time_code = {},
                                     .products = {"/beauty"}})
                      .has_value());
    } else if (received.kind == MessageKind::kZoneRequest && !handed) {
      handed = true;
      const protocol::ProductFrame product = ProductFrameOf(0, 0);
      ASSERT_TRUE(protocol::Send(
                      coordinator_node,
                      protocol::HandedZone{
                          .product = product,
                          .zone = {.first = base::quantity::ImageTileIndex(0),
                                   .end = base::quantity::ImageTileIndex(1)},
                          .passes = BatchOf(0, kPasses),
                          .film_interval = protocol::kFirstFilmInterval})
                      .has_value());
      ASSERT_TRUE(
          protocol::Send(coordinator_node,
                         protocol::HandedZone{
                             .product = product,
                             .passes = BatchOf(0, 0),
                             .film_interval = protocol::kFirstFilmInterval})
              .has_value());
    } else if (received.kind == MessageKind::kHeartbeat) {
      const auto beat = protocol::ReadHeartbeat(received.payload);
      ASSERT_TRUE(beat.has_value()) << beat.error().message();
      EXPECT_EQ(beat->frame.Value(), 0U);
      // Once the frame has begun, a heartbeat holds one count per product.
      if (!beat->finished.empty()) {
        ASSERT_EQ(beat->finished.size(), 1U);
        heard.push_back(beat->finished.front().Value());
      }
    }
  }
  ASSERT_TRUE(coordinator_node.Send(MessageKind::kEnd, {}).has_value());
  // The render node sends its figures, then waits for the coordinator node to
  // close.
  coordinator_node.Close();
  serving.join();
  EXPECT_EQ(end, RunEnd::kRunEnded);

  // No count is fewer than the count before. The last count holds every
  // pass, so no count holds more than the product's passes.
  ASSERT_FALSE(heard.empty());
  EXPECT_TRUE(std::ranges::is_sorted(heard));
  EXPECT_EQ(heard.back(), kPasses);
}

}  // namespace
}  // namespace umbra::network::service
