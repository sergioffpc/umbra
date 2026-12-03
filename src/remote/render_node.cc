// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves its coordinator's run. What it does, and the
// messages it exchanges, are in include/umbra/remote/render_node.h.
//
// 1. Wait for the run, open the stage with the feeds of FrameFeeds as its
//    products' passes, timing the load, and join; wait to be accepted.
// 2. For each frame announced, on a thread of its own: start it on the
//    stage, which syncs and commits it, say so, then finish it, which
//    returns once every product has rendered; each product's merged film
//    is sent from the stage's Merged as its devices leave it, while they
//    render the later products.
// 3. Meanwhile, on the calling thread, hand each block received to its
//    product frame's feed: a block of a later product, or an empty one,
//    ends the feeds of the products before it, or its own.
// 4. Each feed is a BlockFeed whose own requests are not sent: FrameFeeds
//    decides, before and after each batch a device takes, whether the
//    passes at hand, received and not yet taken, have fallen below the
//    devices, and asks then, one request at a time.
// 5. A product's merged film is due once its devices have left it: the
//    frame's thread says so (kFilmReady) and waits for the coordinator to
//    let it send (kFilmSend), which the calling thread receives, then sends
//    it from the merged planes, where they lie, through the Outbox, so that
//    block requests go out between its chunks. The planes are valid only
//    during Merged, which returns once the film is out.
// 6. Every kHeartbeatInterval of the clock, a thread of its own posts a
//    heartbeat through the Outbox: the frame, and the passes each of its
//    feeds' devices have rendered so far (PassFeed::Rendered).

#include "umbra/remote/render_node.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "outbox.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/blocks.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// How long a Receive waits before the service looks at its frame again.
constexpr std::chrono::milliseconds kPoll{250};

class FrameFeeds;

// The feed of one product frame: a BlockFeed that asks nothing itself,
// whose devices' takes FrameFeeds watches to ask for passes.
class NodeFeed final : public device::PassFeed {
 public:
  // A feed whose takes `owner`, which outlives it, watches.
  explicit NodeFeed(FrameFeeds& owner UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : owner_(&owner), blocks_(1, [](std::uint32_t, std::uint64_t) {}) {}

  // Asks for passes when due, takes a batch from the blocks, waiting for
  // one when none is at hand, and asks again when due.
  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override;

  // Counts `batch`'s passes as finished.
  void Rendered(device::PassBatch batch) override {
    finished_.fetch_add(batch.size(), std::memory_order_relaxed);
  }

  // The blocks it holds.
  [[nodiscard]] BlockFeed& blocks() UMBRA_LIFETIMEBOUND { return blocks_; }

  // The passes its devices have finished so far.
  [[nodiscard]] std::uint64_t finished() const {
    return finished_.load(std::memory_order_relaxed);
  }

 private:
  FrameFeeds* owner_;
  BlockFeed blocks_;
  // See finished(). Relaxed: a count for the heartbeat, which publishes
  // nothing else.
  std::atomic<std::uint64_t> finished_{0};
};

// The feeds of the frame the render node renders, one per product frame,
// the requests for their passes, and where their merged films go: the
// coordinator, through `outbox`, once it lets them. Thread-safe.
class FrameFeeds final : public device::ProductPasses {
 public:
  // Feeds of a render node of `devices` devices, at least 1, which asks
  // and sends through `outbox`, which outlives it.
  FrameFeeds(Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
             std::uint32_t devices)
      : outbox_(&outbox), devices_(devices) {}

  // Begins frame `frame`, of `products` products, whose feeds replace the
  // last frame's, which no device takes from any more; asks for nothing
  // until Committed.
  void Begin(std::uint32_t frame, std::size_t products) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    frame_ = frame;
    feeds_.clear();
    given_.assign(products, 0);
    for (std::size_t index = 0; index < products; ++index) {
      feeds_.push_back(std::make_unique<NodeFeed>(*this));
    }
    asking_ = Asking::kNo;
    commit_ = Commit::kPending;
    granted_.clear();
  }

  // The frame is committed on every device: asks for its first passes.
  void Committed() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      commit_ = Commit::kDone;
    }
    AskIfDue();
  }

  // Takes `block`, from the coordinator: its passes join its product
  // frame's feed, and the feeds of the products before it end, as do its
  // own when it is empty. A block of another frame is dropped.
  void Give(const PassBlock& block) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (block.product.frame != frame_ ||
          block.product.product >= feeds_.size()) {
        UMBRA_LOG_DEBUG(kCluster, "a block of frame {}, product {} dropped",
                        block.product.frame, block.product.product);
        return;
      }
      for (std::size_t index = 0; index < block.product.product; ++index) {
        feeds_.at(index)->blocks().Give({.first = 0, .end = 0});
      }
      if (block.passes.IsEmpty()) {
        feeds_.at(block.product.product)->blocks().Give(block.passes);
        return;
      }
      given_.at(block.product.product) += block.passes.size();
      asking_ = Asking::kNo;
      feeds_.at(block.product.product)->blocks().Give(block.passes);
    }
    AskIfDue();
  }

  // The heartbeat: the frame, and the passes finished of each of its
  // products; none before the first frame begins.
  [[nodiscard]] NodeHeartbeat Heartbeat() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    NodeHeartbeat heartbeat{.frame = frame_, .finished = {}};
    for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
      heartbeat.finished.push_back(feed->finished());
    }
    return heartbeat;
  }

  // Ends every feed at once: the devices take nothing more, and a film
  // waiting to be let go is not sent.
  void Stop() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
        feed->blocks().Stop();
      }
      stopped_ = Stopped::kYes;
    }
    granted_changed_.notify_all();
  }

  // The coordinator lets the render node send its film of `product`.
  void Grant(ProductFrame product) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      granted_.push_back(product);
    }
    granted_changed_.notify_all();
  }

  // Asks for passes when the frame is committed, no request is waiting,
  // and the passes at hand are fewer than the devices.
  void AskIfDue() UMBRA_EXCLUDES(mutex_) {
    std::uint32_t frame = 0;
    {
      const std::scoped_lock lock(mutex_);
      if (commit_ == Commit::kPending || asking_ == Asking::kWaiting ||
          AtHand() >= devices_) {
        return;
      }
      asking_ = Asking::kWaiting;
      frame = frame_;
    }
    if (auto sent = outbox_->Post([frame](cluster::Connection& connection) {
          return Send(connection, PassRequest{.frame = frame});
        });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a block request not sent: {}",
                      sent.error().message());
    }
  }

  [[nodiscard]] device::PassFeed* UMBRA_NULLABLE
  FeedOf(std::size_t index) override UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return index < feeds_.size() ? feeds_.at(index).get() : nullptr;
  }

  void Merged(std::size_t index, std::span<const device::FilmVar> planes,
              const device::PassRanges& ranges) override
      UMBRA_EXCLUDES(mutex_) {
    std::uint32_t frame = 0;
    {
      const std::scoped_lock lock(mutex_);
      frame = frame_;
    }
    const ProductFrame product{
        .frame = frame,
        .product = static_cast<std::uint32_t>(index),
    };
    const auto sent =
        outbox_
            ->Post([product](cluster::Connection& connection) {
              return Send(connection, FilmReady{.product = product});
            })
            .and_then([&] { return AwaitGrant(product); })
            .and_then([&] {
              return outbox_->SendFilm(FilmSender(product, ranges, planes));
            });
    if (!sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the film of frame {}, product {} not sent: {}",
                      frame, index, sent.error().message());
    }
  }

 private:
  // Whether a request waits for its block.
  enum class Asking : std::uint8_t { kNo, kWaiting };

  // Waits for the coordinator to let the film of `product` go; fails with
  // kUnavailable when the feeds stop first.
  [[nodiscard]] std::expected<void, core::Error> AwaitGrant(
      ProductFrame product) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    while (stopped_ == Stopped::kNo &&
           !std::ranges::contains(granted_, product)) {
      granted_changed_.wait(mutex_);
    }
    if (stopped_ == Stopped::kYes) {
      return std::unexpected(
          core::Error(core::ErrorCode::kUnavailable, "the run ended first"));
    }
    std::erase(granted_, product);
    return {};
  }

  // The passes received and not yet taken by a device, in every feed.
  [[nodiscard]] std::uint64_t AtHand() const UMBRA_REQUIRES(mutex_) {
    std::uint64_t at_hand = 0;
    for (std::size_t index = 0; index < feeds_.size(); ++index) {
      const std::uint64_t taken = feeds_.at(index)->blocks().taken();
      const std::uint64_t given = given_.at(index);
      at_hand += given > taken ? given - taken : 0;
    }
    return at_hand;
  }

  Outbox* outbox_;
  // The devices of the render node: the passes at hand below which it asks.
  std::uint32_t devices_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // The frame rendering.
  std::uint32_t frame_ UMBRA_GUARDED_BY(mutex_) = 0;
  // One per product of the frame, in their order.
  std::vector<std::unique_ptr<NodeFeed>> feeds_ UMBRA_GUARDED_BY(mutex_);
  // The passes received for each, in the same order.
  std::vector<std::uint64_t> given_ UMBRA_GUARDED_BY(mutex_);
  // See Asking.
  Asking asking_ UMBRA_GUARDED_BY(mutex_) = Asking::kNo;
  // Whether the frame is committed, before which it asks for nothing.
  enum class Commit : std::uint8_t { kPending, kDone };
  Commit commit_ UMBRA_GUARDED_BY(mutex_) = Commit::kPending;
  // The product frames whose films the coordinator has let go, not yet
  // sent.
  std::vector<ProductFrame> granted_ UMBRA_GUARDED_BY(mutex_);
  // Whether the feeds have stopped, after which no film is sent.
  enum class Stopped : std::uint8_t { kNo, kYes };
  Stopped stopped_ UMBRA_GUARDED_BY(mutex_) = Stopped::kNo;
  // Signalled when granted_ or stopped_ changes; waits on mutex_ itself.
  std::condition_variable_any granted_changed_;
};

device::PassBatch NodeFeed::Take(std::uint32_t size) {
  owner_->AskIfDue();
  const device::PassBatch batch = blocks_.Take(size);
  owner_->AskIfDue();
  return batch;
}

// A message of the coordinator, received whole, or why there is none.
struct Message {
  // kMessage, or kClosed when the connection closed or failed.
  ReceiveStatus status = ReceiveStatus::kClosed;
  MessageKind kind = MessageKind::kNone;
  // Valid until the next Receive.
  std::span<const std::byte> payload;
};

// The next message on `connection`, waiting as long as it takes.
Message Await(cluster::Connection& connection) {
  while (true) {
    const auto received = connection.Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      return {};
    }
    if (received->status == ReceiveStatus::kMessage) {
      return {
          .status = ReceiveStatus::kMessage,
          .kind = received->kind,
          .payload = received->payload,
      };
    }
    std::this_thread::yield();
  }
}

// Posts a heartbeat of `feeds` through `outbox` every kHeartbeatInterval
// of `clock`, until `stop` is requested; a heartbeat not sent is logged at
// debug only, since the thread that receives finds the connection closed.
void Beat(const std::stop_token& stop, Outbox& outbox, const FrameFeeds& feeds,
          const Clock& clock) {
  core::ConfigureThread("heartbeat");
  // An interruptible sleep: it wakes every kPoll to read the clock, a
  // test's own included, or at once when `stop` is requested.
  std::mutex sleeping;
  std::condition_variable_any wake;
  std::unique_lock lock(sleeping);
  auto next = clock() + kHeartbeatInterval;
  while (!wake.wait_for(lock, stop, kPoll, [] { return false; }) &&
         !stop.stop_requested()) {
    if (clock() < next) {
      continue;
    }
    if (auto sent = outbox.Post(
            [heartbeat = feeds.Heartbeat()](cluster::Connection& connection) {
              return Send(connection, heartbeat);
            });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a heartbeat not sent: {}",
                      sent.error().message());
    }
    next = clock() + kHeartbeatInterval;
  }
}

// How the frame rendering has gone so far.
enum class FrameState : std::uint8_t { kRendering, kDone, kFailed };

// The frames of a run on the render node: the calling thread receives the
// coordinator's messages and hands the blocks to the feeds, while a thread
// of its own renders the frame announced last on the stage.
class FrameService {
 public:
  // Renders the frames of `run`, announced on `connection`, on `stage`, its
  // products' passes from `feeds`; all three outlive it.
  FrameService(cluster::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
               Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RunMessage& run UMBRA_LIFETIME_CAPTURE_BY_THIS,
               NodeStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
               FrameFeeds& feeds UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : connection_(&connection),
        outbox_(&outbox),
        run_(&run),
        stage_(&stage),
        feeds_(&feeds) {}

  // Receives and acts on the coordinator's messages until the run ends.
  [[nodiscard]] RunEnd Run() {
    while (true) {
      if (const auto ended = Step()) {
        return End(*ended);
      }
    }
  }

 private:
  // Receives the next message, if one arrives within kPoll, and acts on
  // it; gives how the run ends, when it does.
  [[nodiscard]] std::optional<RunEnd> Step() {
    const auto received = connection_->Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      UMBRA_LOG_WARNING(kCluster, "Lost the coordinator");
      return RunEnd::kCoordinatorLost;
    }
    if (received->status == ReceiveStatus::kMessage) {
      return Handle(received->kind, received->payload);
    }
    // No message: a frame that failed ends the run.
    if (State() == FrameState::kFailed) {
      connection_->Close();
      return RunEnd::kFailed;
    }
    std::this_thread::yield();
    return std::nullopt;
  }

  // Acts on a message of `kind` whose payload is `payload`; gives how the
  // run ends, when it does.
  [[nodiscard]] std::optional<RunEnd> Handle(
      MessageKind kind, std::span<const std::byte> payload) {
    switch (kind) {
      case MessageKind::kBlock:
        if (const auto block = ReadBlock(payload); block.has_value()) {
          feeds_->Give(*block);
        }
        return std::nullopt;
      case MessageKind::kFilmSend:
        if (const auto grant = ReadFilmGrant(payload); grant.has_value()) {
          feeds_->Grant(grant->product);
        }
        return std::nullopt;
      case MessageKind::kFrame:
        return Start(payload);
      case MessageKind::kEnd:
        return RunEnd::kRunEnded;
      default:
        UMBRA_LOG_DEBUG(kCluster, "a {} message ignored",
                        cluster::MessageKindName(kind));
        return std::nullopt;
    }
  }

  // Starts rendering the frame announced in `payload`, once the frame
  // before has rendered: the coordinator announces a frame only once every
  // pass of the one before is folded. Gives kFailed for a malformed one.
  [[nodiscard]] std::optional<RunEnd> Start(
      std::span<const std::byte> payload) {
    const auto frame = ReadFrame(payload);
    if (!frame.has_value() || frame->frame >= run_->time_codes.size()) {
      UMBRA_LOG_WARNING(kCluster, "A malformed frame from the coordinator");
      connection_->Close();
      return RunEnd::kFailed;
    }
    rendering_.reset();
    feeds_->Begin(frame->frame, frame->products.size());
    SetState(FrameState::kRendering);
    rendering_.emplace(
        [this, number = frame->frame, time_code = frame->time_code] {
          core::ConfigureThread("frame");
          Render(number, time_code);
        });
    return std::nullopt;
  }

  // Renders frame `number`, at `time_code`, on the stage: syncs and
  // commits it, says so, then finishes it, each product's film sent as it
  // is merged.
  void Render(std::uint32_t number, std::optional<double> time_code) {
    auto rendered = stage_->StartFrame(time_code).and_then([&] {
      return outbox_->Post([number](cluster::Connection& connection) {
        return Send(connection, CommittedFrame{.frame = number});
      });
    });
    if (rendered.has_value()) {
      feeds_->Committed();
      rendered = stage_->FinishFrame();
    }
    if (!rendered.has_value()) {
      UMBRA_LOG_WARNING(kCluster, "Frame {} failed: {}", number,
                        rendered.error().message());
    }
    SetState(rendered.has_value() ? FrameState::kDone : FrameState::kFailed);
  }

  // Ends the run as `how`: the feeds hand out nothing more, and the frame
  // rendering, if any, finishes.
  RunEnd End(RunEnd how) {
    feeds_->Stop();
    rendering_.reset();
    return how;
  }

  [[nodiscard]] FrameState State() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return state_;
  }

  void SetState(FrameState state) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    state_ = state;
  }

  cluster::Connection* connection_;
  Outbox* outbox_;
  const RunMessage* run_;
  NodeStage* stage_;
  FrameFeeds* feeds_;
  // Guards state_, which the frame's thread writes.
  mutable std::mutex mutex_;
  FrameState state_ UMBRA_GUARDED_BY(mutex_) = FrameState::kDone;
  // Renders the frame announced last, if any; destroyed first.
  std::optional<std::jthread> rendering_;
};

// The run the coordinator sends first on `connection`; how the run ends,
// logged, when it is lost or sends something else.
std::expected<RunMessage, RunEnd> AwaitRun(cluster::Connection& connection) {
  const Message first = Await(connection);
  if (first.status != ReceiveStatus::kMessage ||
      first.kind != MessageKind::kRun) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator before its run");
    return std::unexpected(RunEnd::kCoordinatorLost);
  }
  auto run = ReadRun(first.payload);
  if (!run.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "A malformed run from the coordinator");
    connection.Close();
    return std::unexpected(RunEnd::kFailed);
  }
  return *std::move(run);
}

// Waits for the coordinator on `connection` to accept the render node;
// gives how the run ends when it does not.
std::optional<RunEnd> AwaitAcceptance(cluster::Connection& connection) {
  const Message answer = Await(connection);
  if (answer.status != ReceiveStatus::kMessage) {
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator before it accepted");
    return RunEnd::kCoordinatorLost;
  }
  if (answer.kind == MessageKind::kRefused) {
    const auto refusal = ReadRefusal(answer.payload);
    UMBRA_LOG_WARNING(kCluster, "The coordinator refused this render node: {}",
                      refusal.has_value() ? refusal->reason : "no reason");
    return RunEnd::kRefused;
  }
  if (answer.kind != MessageKind::kAccepted) {
    connection.Close();
    return RunEnd::kFailed;
  }
  return std::nullopt;
}

// Joins the run `run` of the coordinator of `link`, whose control
// connection is open, as `node`, whose stage took `load_time` to open, and
// waits to be accepted; gives how the run ends when it is not.
std::optional<RunEnd> Join(cluster::Link& link, const RenderNode& node,
                           const RunMessage& run,
                           std::chrono::nanoseconds load_time) {
  cluster::Connection& connection = *link.control;
  const NodeJoin join{
      .host = node.host,
      .devices = node.devices,
      .load_time = load_time,
  };
  if (!Send(connection, join).has_value()) {
    return RunEnd::kCoordinatorLost;
  }
  if (const auto refused = AwaitAcceptance(connection)) {
    return refused;
  }
  UMBRA_LOG_INFO(kCluster, "Joined the run of {} as render node {}", run.scene,
                 link.session);
  return std::nullopt;
}

}  // namespace

RunEnd ServeRun(cluster::Link& link, const RenderNode& node,
                const StageOpener& open, const Clock& clock) {
  if (link.control == nullptr) {
    return RunEnd::kCoordinatorLost;
  }
  cluster::Connection& connection = *link.control;
  const auto run = AwaitRun(connection);
  if (!run.has_value()) {
    return run.error();
  }
  // Destroyed after the stage, whose products take their passes from it.
  Outbox outbox(connection);
  FrameFeeds feeds(outbox, static_cast<std::uint32_t>(
                               std::max<std::size_t>(node.devices.size(), 1)));
  const auto start = clock();
  auto stage = open(run->scene, run->settings, feeds);
  const auto loaded = clock();
  if (!stage.has_value()) {
    UMBRA_LOG_WARNING(kCluster, "Cannot open {}: {}", run->scene,
                      stage.error().message());
    connection.Close();
    return RunEnd::kFailed;
  }
  if (const auto refused = Join(
          link, node, *run,
          std::chrono::duration_cast<std::chrono::nanoseconds>(loaded - start));
      refused.has_value()) {
    return *refused;
  }
  // Beats while the run is served; stopped before the feeds and the outbox
  // it reads go.
  const std::jthread beating(Beat, std::ref(outbox), std::cref(feeds),
                             std::cref(clock));
  return FrameService(connection, outbox, *run, **stage, feeds).Run();
}

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
