// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The feeds of the frame a render node renders, one per product frame. The
// devices take the passes of the coordinator node's blocks from a feed. They
// hand their device films over to it too. The feeds send the requests for more
// passes and the partial films. src/network/service/render_node.cc holds the
// run they serve and its steps. include/umbra/network/service/render_node.h
// holds what the render node exchanges with the coordinator node.
//
// A product frame's feed holds its blocks in a BlockFeed
// (include/umbra/contract/pass/blocks.h), which asks for nothing itself. The
// feed is also the product frame's FilmSchedule
// (include/umbra/contract/film/host_film.h). The feeds ask for passes as the
// devices take them. They have a partial film made and sent every T, the
// film interval of the last block received
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). Both go
// through the render node's Outbox (src/network/service/outbox.h), so no device
// waits on a send. Steps 4 to 6 of src/network/service/render_node.cc say when
// the feeds ask, and when a film goes.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "outbox.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

class FrameFeeds;

// The feed of one product frame. It holds a BlockFeed, which asks for
// nothing. FrameFeeds watches the devices' takes and asks for passes. The
// feed is also the schedule of the product frame's partial films, whose
// state FrameFeeds keeps.
class NodeFeed final : public contract::pass::PassFeed,
                       public contract::product::FilmSchedule {
 public:
  // The feed of the `index`th product of the frame. `owner` watches its
  // takes and batches, and outlives it. The feed shares `board` with the
  // frame's other feeds.
  NodeFeed(FrameFeeds& owner UMBRA_LIFETIME_CAPTURE_BY_THIS,
           base::quantity::ProductIndex index,
           std::shared_ptr<contract::pass::FeedBoard> board)
      : owner_(&owner),
        index_(index),
        board_(std::move(board)),
        blocks_(board_.get(), index) {}

  // Asks for passes when due, then takes a batch from the blocks. It waits
  // for one when none is at hand, and asks again when due.
  [[nodiscard]] contract::film::PassBatch Take(
      base::quantity::PassCount size) override;

  // Works as Take. Before it waits, it marks the product frame's next film
  // due as soon as it holds a pass. `idle` hands the device film over.
  [[nodiscard]] contract::film::PassBatch TakeOrIdle(
      base::quantity::PassCount size, contract::pass::FeedIdle& idle) override;

  // Works as BlockFeed's, and marks the film due before the device waits,
  // as TakeOrIdle does.
  [[nodiscard]] contract::pass::AfterRefusal AwaitChange(
      contract::pass::FeedIdle& idle) override;

  // See BlockFeed.
  void OnTakersChanged() override { blocks_.OnTakersChanged(); }

  // Halts the render, as a failing device does. The devices take nothing
  // more.
  void OnCounterStopped() override { blocks_.Leave(); }

  // See BlockFeed.
  [[nodiscard]] bool IsOver() const override { return blocks_.IsOver(); }
  [[nodiscard]] base::quantity::PassCount AtHand() const override {
    return blocks_.AtHand();
  }

  // Asks the devices for their device films once T has passed since the
  // last partial film.
  void AfterBatch() override;

  // Says the film is due once a device has handed its device film over
  // since the devices were asked.
  void AfterHandOver() override;

  // Counts the passes of `batch` as finished.
  void Rendered(contract::film::PassBatch batch) override {
    finished_.fetch_add(batch.size().Value(), std::memory_order_relaxed);
  }

  // The feed takes the passes a device loses back: it sends them to the
  // coordinator node, which hands them out again.
  [[nodiscard]] bool CanTakeBack() const override { return true; }

  // Sends `lost` to the coordinator node (kPassesLost).
  void Lost(const contract::film::LostPasses& lost) override;

  // The blocks the feed holds.
  [[nodiscard]] contract::pass::BlockFeed& blocks() UMBRA_LIFETIMEBOUND {
    return blocks_;
  }

  // The passes the feed's devices have finished so far.
  [[nodiscard]] base::quantity::PassCount finished() const {
    return base::quantity::PassCount(finished_.load(std::memory_order_relaxed));
  }

 private:
  FrameFeeds* owner_;
  base::quantity::ProductIndex index_;
  // Shared by the frame's feeds, and kept by each. The feeds may outlive
  // the frame.
  std::shared_ptr<contract::pass::FeedBoard> board_;
  contract::pass::BlockFeed blocks_;
  // See finished(), as the raw number an atomic adds to. The order is
  // relaxed: the count serves the heartbeat, which publishes nothing else.
  std::atomic<std::uint32_t> finished_{0};
};

// The feeds of the frame the render node renders, one per product frame.
// FrameFeeds asks for their passes. It sends their partial films to the
// coordinator node through `outbox`, once the coordinator node grants each. A
// thread of its own, the films' thread, sends them. Thread-safe.
class FrameFeeds final : public contract::pass::ProductPasses {
 public:
  // Feeds that ask and send through `outbox`. They send a partial film of
  // each product frame every T of the last block, as `clock` tells the
  // time. `outbox` and `clock` outlive the feeds.
  FrameFeeds(Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
             const protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : outbox_(&outbox), clock_(&clock), sender_([this] { SendFilms(); }) {}

  FrameFeeds(const FrameFeeds&) = delete;
  FrameFeeds& operator=(const FrameFeeds&) = delete;
  FrameFeeds(FrameFeeds&&) = delete;
  FrameFeeds& operator=(FrameFeeds&&) = delete;
  // Stops the films' thread, which waits on this object's members.
  ~FrameFeeds() override { Stop(); }

  // Prepares the feeds of frame `frame`, which syncs while the frame begun
  // last renders. From now until Begin, FeedOf gives these feeds, one per
  // product it is asked for.
  void Prepare(base::quantity::FrameIndex frame) UMBRA_EXCLUDES(mutex_);

  // Begins frame `frame`, the one prepared last, with `products` products.
  // Its feeds replace the last frame's, which no device takes from any
  // more. A frame that was not prepared gets new feeds. The feeds ask for
  // nothing until Committed.
  void Begin(base::quantity::FrameIndex frame,
             base::quantity::ProductCount products) UMBRA_EXCLUDES(mutex_);

  // Records that every device has committed the frame, and `fit` of them
  // fit it. T runs from now. Asks for the first passes, unless no device
  // fits.
  void Committed(std::uint32_t fit) UMBRA_EXCLUDES(mutex_);

  // Takes `block` from the coordinator node:
  // - its T becomes the render node's T for every product frame, even when
  //   its passes are dropped;
  // - its passes join its product frame's feed, which reopens if its
  //   devices had left it;
  // - a device that waits in another feed, with none at hand, leaves that
  //   feed for this one;
  // - an empty block ends its own feed alone.
  // The passes are dropped when the block is of another frame or of no
  // product of the frame. They are dropped too when they take the product
  // frame's count past 32 bits (include/umbra/contract/film/film_layout.h).
  void Give(const protocol::PassBlock& block) UMBRA_EXCLUDES(mutex_);

  // An instant on the clock of the films' sends. It holds when the instant
  // was, and the time films had spent going out by then.
  struct Mark {
    std::chrono::steady_clock::time_point when;
    std::chrono::steady_clock::duration sending{};
  };

  // Now, on the clock of the films' sends.
  [[nodiscard]] Mark SendMark() const UMBRA_EXCLUDES(mutex_);

  // Records that a device waited for passes from `start` until now. The
  // time a film went out meanwhile counts into the frame's film wait.
  void WaitedSince(const Mark& start) UMBRA_EXCLUDES(mutex_);

  // The film wait: the time the devices waited for passes while a film was
  // going out, since the frame began, summed over the devices.
  [[nodiscard]] std::chrono::steady_clock::duration film_wait() const
      UMBRA_EXCLUDES(mutex_);

  // The heartbeat: the frame, and the passes finished of each of its
  // products. It holds no product before the first frame begins.
  [[nodiscard]] protocol::NodeHeartbeat Heartbeat() const
      UMBRA_EXCLUDES(mutex_);

  // Records that frame `frame` is announced. When the frame begun last is
  // older, the coordinator node has moved on from it, and it has no pass left
  // for the render node. Each of its feeds then ends. Its devices leave it
  // once they have rendered what they hold.
  void Announced(base::quantity::FrameIndex frame) UMBRA_EXCLUDES(mutex_);

  // Makes the render node leave. Every feed hands out nothing more,
  // including those of the frame syncing and those made from now on. The
  // devices finish the batch each holds. The films of what they rendered
  // go as each product frame ends.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // Sends the coordinator node the passes of the `index`th product that a
  // device lost as it failed (kPassesLost). The coordinator node hands
  // them out again. The heartbeats keep counting the passes of them the
  // device finished. The message says how many those are.
  void Lost(base::quantity::ProductIndex index,
            const contract::film::LostPasses& lost) UMBRA_EXCLUDES(mutex_);

  // Records that a device of the `index`th product is about to wait for
  // passes. The product frame's next film is due as soon as it holds a
  // pass, T or not. The waiting devices render nothing more of it
  // meanwhile.
  void Waiting(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_);

  // Records that a device of the `index`th product, about to wait for
  // passes, has handed its device film over. It acts as Waiting does. It
  // says the film is due now when no film of the product frame is due yet.
  // Otherwise the films' thread says it once that film is out. A film
  // granted between Waiting and the hand-over took nothing of it. That
  // film cleared the urgency as it was taken.
  void HandedOverWaiting(base::quantity::ProductIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Ends every feed at once, including those of the frame syncing and
  // those made from now on. The devices take nothing more. A film waiting
  // for its grant is not sent.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // Records that the coordinator node grants the render node's film of
  // `product`. The films' thread then sends it. A grant of a film that is
  // not due is dropped.
  void Grant(protocol::ProductFrame product) UMBRA_EXCLUDES(mutex_);

  // Records that a device has rendered a batch of the `index`th product.
  // Asks the devices to hand their device films over, once T has passed
  // since the last partial film and they are not asked yet.
  void AfterBatch(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_);

  // Says the partial film of the `index`th product is due, when:
  // - the film is wanted (see PartialFilmFeed::IsWanted);
  // - no film of the product frame is due yet;
  // - the devices have handed a pass over since the last take.
  void ReadyIfHandedOver(base::quantity::ProductIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Asks for passes when three things hold: the frame is committed, no
  // request waits, and the passes at hand are fewer than the devices that
  // fit the frame.
  void AskIfDue() UMBRA_EXCLUDES(mutex_);

  [[nodiscard]] contract::pass::PassFeed* UMBRA_NULLABLE
  FeedOf(base::quantity::ProductIndex index) override UMBRA_EXCLUDES(mutex_);

  contract::product::FilmSchedule& Rendering(
      base::quantity::ProductIndex index,
      contract::pass::PartialFilms& films) override UMBRA_EXCLUDES(mutex_);

  void Finished(base::quantity::ProductIndex index) override
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a request waits for its block.
  enum class Asking : std::uint8_t { kNo, kWaiting };
  // Whether the devices were asked to hand their device films over since
  // the product frame's last partial film.
  enum class Handing : std::uint8_t { kNo, kAsked };
  // Where the next partial film of a product frame stands.
  enum class Due : std::uint8_t {
    // Not due.
    kNo,
    // Due: kFilmReady is posted, and kFilmSend is awaited.
    kAsked,
    // Granted by the coordinator node: the films' thread takes and sends it.
    kGranted,
    // Being sent by the films' thread.
    kSending,
  };

  // Whether a device waits for passes of a product frame since its last
  // partial film was taken.
  enum class Urgent : std::uint8_t { kNo, kYes };

  // The feed of one product frame's partial films to the coordinator node.
  struct PartialFilmFeed {
    // What the devices hand their device films over to. It is null before
    // Rendering and after Finished.
    contract::pass::PartialFilms* UMBRA_NULLABLE films = nullptr;
    // When the last partial film was taken, or the render started.
    std::chrono::steady_clock::time_point last;
    // See Handing, Due and Urgent.
    Handing handing = Handing::kNo;
    Due due = Due::kNo;
    Urgent urgent = Urgent::kNo;

    // Whether what is handed over is to go. It is when the devices were
    // asked for it, T having passed, or when a device waits for passes.
    [[nodiscard]] bool IsWanted() const {
      return handing == Handing::kAsked || urgent == Urgent::kYes;
    }
  };

  // Waits for the partial film of the `index`th product in flight, if any.
  // Then gives whether the devices have handed passes over since. If they
  // have, it marks the last film due, and the caller says so. Once nothing
  // is handed over, or the feeds stop, it drops its pointer to the partial
  // films and gives false. The caller frees them then.
  //
  // It waits for a film the films' thread is sending even once the feeds
  // stop. That send reads the partial films and the render buffers in
  // place. The send ends promptly, since the feeds stop as a run's
  // connection is closed, or read.
  [[nodiscard]] bool IsLastFilmDue(base::quantity::ProductIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Has a device waiting in a feed other than the `index`th look at the
  // board again. The `index`th feed has just been given passes.
  void NudgeBesides(base::quantity::ProductIndex index) UMBRA_REQUIRES(mutex_);

  // Makes the feeds and the film schedules of the frame syncing, up to the
  // `index`th product.
  void GrowNext(base::quantity::ProductIndex index) UMBRA_REQUIRES(mutex_);

  // A feed of the `index`th product, on its frame's `board`. It gives
  // nothing once the feeds are stopped or the render node leaves.
  [[nodiscard]] std::unique_ptr<NodeFeed> NewFeed(
      base::quantity::ProductIndex index,
      const std::shared_ptr<contract::pass::FeedBoard>& board)
      UMBRA_REQUIRES(mutex_);

  // The time, as the clock tells it.
  [[nodiscard]] std::chrono::steady_clock::time_point Now() const {
    return (*clock_)();
  }

  // Says the film of the `index`th product of the frame is due (kFilmReady).
  void PostReady(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_);

  // A film the coordinator node granted: its product frame, and what its
  // devices hand their device films over to. Only AwaitGranted makes one,
  // whole, and `films` is never null, so it has no default.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): made whole
  struct Granted {
    protocol::ProductFrame product;
    contract::pass::PartialFilms* films;
  };

  // The films' thread. It sends each film the coordinator node grants, until
  // the feeds stop. Once a film is out, the next is due at once when a device
  // handed its device film over while the film went.
  void SendFilms() UMBRA_EXCLUDES(mutex_);

  // Waits for a film the coordinator node grants, and marks it as sending. T
  // runs again from now, as the film is taken. The devices may be asked for
  // the next film while this one goes. Gives none once the feeds stop.
  [[nodiscard]] std::optional<Granted> AwaitGranted() UMBRA_EXCLUDES(mutex_);

  // The index of a product whose film the coordinator node granted, or none.
  [[nodiscard]] std::optional<base::quantity::ProductIndex> FirstGranted() const
      UMBRA_REQUIRES(mutex_);

  // The mark of `when`, on the clock of the films' sends.
  [[nodiscard]] Mark MarkAt(std::chrono::steady_clock::time_point when) const
      UMBRA_REQUIRES(mutex_);

  // Records that a film is going out from now.
  void StartSending() UMBRA_EXCLUDES(mutex_);

  // Records that the film going out is out. Its time counts into the films'
  // clock.
  void EndSending() UMBRA_EXCLUDES(mutex_);

  // Works as SendMerged, as a send the films' clock counts.
  void SendTaken(contract::pass::PartialFilms& partial,
                 protocol::ProductFrame product);

  // Takes from `partial` what the devices handed over of `product`, merged.
  // Sends it from its planes, where they lie.
  void SendMerged(contract::pass::PartialFilms& partial,
                  protocol::ProductFrame product);

  // The passes received and not yet taken by a device, over every feed.
  [[nodiscard]] base::quantity::PassTotal AtHand() const UMBRA_REQUIRES(mutex_);

  Outbox* outbox_;
  const protocol::Clock* clock_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // T: how often a partial film of each product frame goes, as the last
  // block received gave it.
  std::chrono::duration<double> film_interval_ UMBRA_GUARDED_BY(mutex_) =
      protocol::kFirstFilmInterval;
  // The frame rendering.
  base::quantity::FrameIndex frame_ UMBRA_GUARDED_BY(mutex_);
  // One per product of the frame, in their order.
  std::vector<std::unique_ptr<NodeFeed>> feeds_ UMBRA_GUARDED_BY(mutex_);
  // What the frame's feeds hold, and what the feeds of the frame syncing
  // hold. A device whose feed holds nothing looks at its board.
  std::shared_ptr<contract::pass::FeedBoard> board_ UMBRA_GUARDED_BY(mutex_) =
      std::make_shared<contract::pass::FeedBoard>();
  std::shared_ptr<contract::pass::FeedBoard> next_board_
      UMBRA_GUARDED_BY(mutex_) = std::make_shared<contract::pass::FeedBoard>();
  // The frame prepared, which syncs, with its feeds and film schedules so
  // far, in its products' order.
  base::quantity::FrameIndex next_frame_ UMBRA_GUARDED_BY(mutex_);
  std::vector<std::unique_ptr<NodeFeed>> next_ UMBRA_GUARDED_BY(mutex_);
  std::vector<PartialFilmFeed> next_film_feeds_ UMBRA_GUARDED_BY(mutex_);
  // The devices that fit the frame. The feeds ask for passes when fewer
  // are at hand.
  std::uint32_t fit_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The passes received for each product of the frame, in their order.
  std::vector<base::quantity::PassCount> given_ UMBRA_GUARDED_BY(mutex_);
  // See Asking.
  Asking asking_ UMBRA_GUARDED_BY(mutex_) = Asking::kNo;
  // Whether the frame is committed. The feeds ask for nothing before.
  enum class Commit : std::uint8_t { kPending, kDone };
  Commit commit_ UMBRA_GUARDED_BY(mutex_) = Commit::kPending;
  // One per product of the frame, in their order.
  std::vector<PartialFilmFeed> film_feeds_ UMBRA_GUARDED_BY(mutex_);
  // Whether the feeds have stopped. No film is sent after.
  enum class Stopped : std::uint8_t { kNo, kYes };
  Stopped stopped_ UMBRA_GUARDED_BY(mutex_) = Stopped::kNo;
  // Whether the render node leaves. No feed hands out a pass after.
  enum class Leaving : std::uint8_t { kNo, kYes };
  Leaving leaving_ UMBRA_GUARDED_BY(mutex_) = Leaving::kNo;
  // The time the films sent whole spent going out. The film going out, if
  // any, goes since sending_since_. Both are real time, as a device waits
  // in real time.
  std::chrono::steady_clock::duration sent_time_ UMBRA_GUARDED_BY(mutex_){};
  std::optional<std::chrono::steady_clock::time_point> sending_since_
      UMBRA_GUARDED_BY(mutex_);
  // See film_wait().
  std::chrono::steady_clock::duration film_wait_ UMBRA_GUARDED_BY(mutex_){};
  // Signalled when film_feeds_ or stopped_ changes. It waits on mutex_ itself.
  std::condition_variable_any films_changed_;
  // The films' thread. It is last, so it starts once the rest is made.
  std::jthread sender_;
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
