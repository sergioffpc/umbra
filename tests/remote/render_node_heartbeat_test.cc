// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests a render node's heartbeats (include/umbra/remote/render_node.h).
// Every second of its clock, a render node sends its coordinator node a
// heartbeat. The heartbeat says how many passes the devices have finished
// of each product of the current frame. The counts are cumulative. So the
// coordinator node's progress moves between two partial films.
//
// The test scripts the coordinator node. The render node's stage renders
// nothing. Its one device takes the passes of the first product from its
// feed, batch by batch, as a device's loop does.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/device/batch_log.h"
#include "umbra/device/batch_size.h"
#include "umbra/device/device_kind.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/render/stage_identity.h"

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// The number of passes of the frame's one product.
constexpr std::uint32_t kPasses = 4;

// A clock that moves on by one second at each read. So the heartbeat's
// thread finds a beat due each time it looks.
class SteppedClock {
 public:
  // Returns this clock as a Clock. This clock outlives the Clock.
  [[nodiscard]] Clock AsClock() {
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
// every pass of the product from the feed that its sync took. It takes one
// pass per batch, until the feed ends.
class TakingStage final : public NodeStage {
 public:
  explicit TakingStage(device::ProductPasses& passes) : passes_(&passes) {}

  std::expected<render::StageIdentity, core::Error> Identity() const override {
    return render::StageIdentity{};
  }

  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t /*number*/, std::optional<double> /*time_code*/) override {
    feed_ = passes_->FeedOf(0);
    return std::vector<std::string>{"/beauty"};
  }

  std::expected<std::vector<DeviceCommit>, core::Error> CommitFrame() override {
    return std::vector<DeviceCommit>{{}};
  }

  std::expected<void, core::Error> FinishFrame() override {
    if (feed_ == nullptr) {
      return std::unexpected(
          core::Error(core::ErrorCode::kInternal, "no feed"));
    }
    device::PassCounter counter(kPasses, *feed_);
    device::BatchLog unrecorded;
    return counter.ForEachBatch(
        device::BatchSize::Fixed(1), unrecorded,
        [](device::PassBatch) -> std::expected<void, core::Error> {
          return {};
        });
  }

 private:
  device::ProductPasses* passes_;
  // The feed of the product synced last; null before the first sync.
  device::PassFeed* UMBRA_NULLABLE feed_ = nullptr;
};

// Returns the next message on `connection` within 10 s. It returns kNone
// when no message comes, or when the connection closes.
cluster::Received Next(cluster::Connection& connection) {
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

// A heartbeat says the passes that the devices have finished so far. The
// render node gets all 4 passes of its product in one block. The counts
// it sends never fall, and the last one holds all 4 passes.
TEST(RenderNodeHeartbeatTest, SaysThePassesItsDevicesFinishedCumulative) {
  cluster::ConnectionPair pair = cluster::MakeConnectionPair();
  cluster::Link link{
      .session = 1, .peer = {}, .control = std::move(pair.render_node)};
  SteppedClock clock;
  RunEnd end = RunEnd::kCoordinatorNodeLost;
  std::thread serving([&] {
    end = ServeRun(
        link,
        {.host = "render-01",
         .devices = {{.name = "cpu0",
                      .kind = device::DeviceKind::kCpu,
                      .memory_bytes = 0}}},
        [](std::string_view, std::string_view, device::ProductPasses& passes)
            -> std::expected<std::unique_ptr<NodeStage>, core::Error> {
          return std::make_unique<TakingStage>(passes);
        },
        clock.AsClock());
  });
  cluster::Connection& coordinator_node = *pair.coordinator_node;
  ASSERT_TRUE(Send(coordinator_node, RunMessage{.scene = "scene.usda",
                                                .settings = "/Render/final",
                                                .time_codes = {std::nullopt},
                                                .current_frame = 0})
                  .has_value());

  // The coordinator node accepts the render node's join and announces the
  // frame. At the first block request, the coordinator node sends every pass of
  // the product in one block. Then it sends the empty block that ends the
  // feed.
  std::vector<std::uint32_t> heard;
  bool joined = false;
  bool handed = false;
  while (heard.empty() || heard.back() < kPasses) {
    const cluster::Received received = Next(coordinator_node);
    if (received.kind == MessageKind::kNone) {
      break;
    }
    if (received.kind == MessageKind::kJoin && !joined) {
      joined = true;
      ASSERT_TRUE(
          coordinator_node.Send(MessageKind::kAccepted, {}).has_value());
      ASSERT_TRUE(
          Send(coordinator_node,
               FrameAnnouncement{
                   .frame = 0, .time_code = {}, .products = {"/beauty"}})
              .has_value());
    } else if (received.kind == MessageKind::kBlockRequest && !handed) {
      handed = true;
      const ProductFrame product{.frame = 0, .product = 0};
      ASSERT_TRUE(Send(coordinator_node,
                       PassBlock{.product = product,
                                 .passes = {.first = 0, .end = kPasses},
                                 .film_interval = kFirstFilmInterval})
                      .has_value());
      ASSERT_TRUE(
          Send(coordinator_node, PassBlock{.product = product,
                                           .passes = {.first = 0, .end = 0},
                                           .film_interval = kFirstFilmInterval})
              .has_value());
    } else if (received.kind == MessageKind::kHeartbeat) {
      const auto beat = ReadHeartbeat(received.payload);
      ASSERT_TRUE(beat.has_value()) << beat.error().message();
      EXPECT_EQ(beat->frame, 0U);
      // Once the frame has begun, a heartbeat holds one count per product.
      if (!beat->finished.empty()) {
        ASSERT_EQ(beat->finished.size(), 1U);
        heard.push_back(beat->finished.front());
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
}  // namespace umbra::remote
