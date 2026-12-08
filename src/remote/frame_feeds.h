// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The feeds of the frames a render node renders: one per product frame,
// from which its devices take the passes of the coordinator's blocks and to
// which they hand their films over, with the requests for more passes and
// the partial films they send. The run they serve, and its steps, are in
// src/remote/render_node.cc; what the render node exchanges with the
// coordinator is in include/umbra/remote/render_node.h.
//
// A product frame's feed holds its blocks in a BlockFeed
// (include/umbra/remote/blocks.h), which asks for nothing itself: the
// feeds watch its devices' takes, and ask for passes once those at hand,
// received and not yet taken, fall below the devices that fit the frame,
// one request at a time, so that the devices rarely wait for the round
// trip. The feed is also the product frame's FilmSchedule
// (include/umbra/device/host_film.h): every T, the film interval of the
// last block received
// (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md), the
// devices hand their films over, by swap and zero, and the merged film goes
// once the coordinator lets it (kFilmReady, then kFilmSend), at once when a
// device waits for passes. The requests and the films go through the
// render node's Outbox (src/remote/outbox.h), so that no device waits on a
// send.

#ifndef UMBRA_REMOTE_FRAME_FEEDS_H_
#define UMBRA_REMOTE_FRAME_FEEDS_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "outbox.h"
#include "umbra/core/safety.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/blocks.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

class FrameFeeds;

// The feed of one product frame: a BlockFeed, which asks for nothing,
// whose devices' takes FrameFeeds watches to ask for passes, and the
// schedule of the product frame's partial films, which FrameFeeds keeps.
class NodeFeed final : public device::PassFeed, public device::FilmSchedule {
 public:
  // The feed of the `index`th product of the frame, whose takes and
  // batches `owner`, which outlives it, watches, and which shares `board`
  // with the frame's other feeds.
  NodeFeed(FrameFeeds& owner UMBRA_LIFETIME_CAPTURE_BY_THIS, std::size_t index,
           std::shared_ptr<FeedBoard> board)
      : owner_(&owner),
        index_(index),
        board_(std::move(board)),
        blocks_(board_.get(), index) {}

  // Asks for passes when due, takes a batch from the blocks, waiting for
  // one when none is at hand, and asks again when due.
  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override;

  // Take, but before it waits, says its product frame's next film is due
  // as soon as it holds a pass, and has `idle` hand the device's film over.
  [[nodiscard]] device::PassBatch TakeOrIdle(std::uint32_t size,
                                             device::FeedIdle& idle) override;

  // The render is halted, as a device that fails halts it: its devices
  // take nothing more.
  void OnCounterStopped() override { blocks_.Leave(); }

  // See BlockFeed.
  [[nodiscard]] bool IsOver() const override { return blocks_.IsOver(); }
  [[nodiscard]] bool HasAtHand() const override { return blocks_.HasAtHand(); }

  // Asks the devices for their films once T has passed since the last
  // partial film.
  void AfterBatch() override;

  // Says the film is due once a device has handed its film over since the
  // devices were asked.
  void AfterHandOver() override;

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
  std::size_t index_;
  // Shared by the frame's feeds, which may outlive the frame's: kept by
  // each.
  std::shared_ptr<FeedBoard> board_;
  BlockFeed blocks_;
  // See finished(). Relaxed: a count for the heartbeat, which publishes
  // nothing else.
  std::atomic<std::uint64_t> finished_{0};
};

// The feeds of the frame the render node renders, one per product frame,
// the requests for their passes, and where their partial films go: the
// coordinator, through `outbox`, once it lets them, from a thread of its
// own. Thread-safe.
class FrameFeeds final : public device::ProductPasses {
 public:
  // Feeds of a render node which asks and sends through `outbox`, a
  // partial film of each product frame every T of its last block as
  // `clock` tells the time; `outbox` and `clock` outlive it.
  FrameFeeds(Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
             const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : outbox_(&outbox), clock_(&clock), sender_([this] { SendFilms(); }) {}

  FrameFeeds(const FrameFeeds&) = delete;
  FrameFeeds& operator=(const FrameFeeds&) = delete;
  FrameFeeds(FrameFeeds&&) = delete;
  FrameFeeds& operator=(FrameFeeds&&) = delete;
  // Stops the films' thread, which waits on this object's members.
  ~FrameFeeds() override { Stop(); }

  // Prepares the feeds of frame `frame`, which syncs while the frame
  // begun last renders: FeedOf gives them from now on, one per product it
  // is asked for, until Begin.
  void Prepare(std::uint32_t frame) UMBRA_EXCLUDES(mutex_);

  // Begins frame `frame`, prepared last, of `products` products, whose
  // feeds replace the last frame's, which no device takes from any more;
  // asks for nothing until Committed.
  void Begin(std::uint32_t frame, std::size_t products) UMBRA_EXCLUDES(mutex_);

  // The frame is committed on every device, `fit` of which fit it: asks
  // for its first passes, unless none did.
  void Committed(std::uint32_t fit) UMBRA_EXCLUDES(mutex_);

  // Takes `block`, from the coordinator: its T is the render node's from
  // now on, for every product frame; its passes join its product frame's
  // feed, reopening it if its devices had left it, and a device that waits
  // in another feed with none at hand leaves it for this one; an empty
  // block ends its feed alone. The passes of a block of another frame are
  // dropped.
  void Give(const PassBlock& block) UMBRA_EXCLUDES(mutex_);

  // An instant on the clock of the films' sends: when it was, and the
  // time films had spent going out by then.
  struct Mark {
    std::chrono::steady_clock::time_point when;
    std::chrono::steady_clock::duration sending{};
  };

  // Now, on the clock of the films' sends.
  [[nodiscard]] Mark SendMark() const UMBRA_EXCLUDES(mutex_);

  // A device waited for passes from `start` until now: the time a film
  // went out meanwhile counts into the frame's film wait.
  void WaitedSince(const Mark& start) UMBRA_EXCLUDES(mutex_);

  // The time the devices waited for passes, since the frame began, while a
  // film was going out, summed over the devices.
  [[nodiscard]] std::chrono::steady_clock::duration film_wait() const
      UMBRA_EXCLUDES(mutex_);

  // The heartbeat: the frame, and the passes finished of each of its
  // products; none before the first frame begins.
  [[nodiscard]] NodeHeartbeat Heartbeat() const UMBRA_EXCLUDES(mutex_);

  // Frame `frame` is announced: the frame begun last, when it is older,
  // has no pass left for the render node, which the coordinator has moved
  // on from, so each of its feeds ends, and its devices leave it once they
  // have rendered what they hold.
  void Announced(std::uint32_t frame) UMBRA_EXCLUDES(mutex_);

  // The render node leaves: every feed, those of the frame syncing and
  // those made from now on included, hands out nothing more, but its
  // devices finish the batch each holds, and the films of what they
  // rendered go as each product frame ends.
  void Leave() UMBRA_EXCLUDES(mutex_);

  // A device of the `index`th product is about to wait for passes: the
  // product frame's next film is due as soon as it holds a pass, T or not,
  // since the devices that wait render nothing more of it meanwhile.
  void Waiting(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // A device of the `index`th product about to wait for passes has handed
  // its film over: as Waiting, and says the film due now if no film of
  // the product frame is due yet, else leaves it to the film's thread once
  // that film is out. A film let go between Waiting and the hand-over
  // took nothing of it, and cleared the urgency as it was taken.
  void HandedOverWaiting(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // Ends every feed at once, those of the frame syncing and those made
  // from now on included: the devices take nothing more, and a film
  // waiting to be let go is not sent.
  void Stop() UMBRA_EXCLUDES(mutex_);

  // The coordinator lets the render node send its film of `product`, which
  // the films' thread then sends. A grant of no film due is dropped.
  void Grant(ProductFrame product) UMBRA_EXCLUDES(mutex_);

  // A device has rendered a batch of the `index`th product: asks the
  // devices to hand their films over once T has passed since its last
  // partial film, and none is asked for yet.
  void AfterBatch(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // Says the `index`th product's film is due, when the devices have handed
  // a pass over since they were asked and no film of it is due yet.
  void ReadyIfHandedOver(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // Asks for passes when the frame is committed, no request is waiting,
  // and the passes at hand are fewer than the devices that fit it.
  void AskIfDue() UMBRA_EXCLUDES(mutex_);

  [[nodiscard]] device::PassFeed* UMBRA_NULLABLE
  FeedOf(std::size_t index) override UMBRA_EXCLUDES(mutex_);

  device::FilmSchedule& Rendering(std::size_t index,
                                  device::PartialFilms& films) override
      UMBRA_EXCLUDES(mutex_);

  void Finished(std::size_t index) override UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a request waits for its block.
  enum class Asking : std::uint8_t { kNo, kWaiting };
  // Whether the devices were asked to hand their films over since the
  // product frame's last partial film.
  enum class Handing : std::uint8_t { kNo, kAsked };
  // Where the next partial film of a product frame is.
  enum class Due : std::uint8_t {
    // Not due.
    kNo,
    // Due: kFilmReady went, and kFilmSend is awaited.
    kAsked,
    // The coordinator let it go: the films' thread takes and sends it.
    kGranted,
    // The films' thread sends it.
    kSending,
  };

  // Whether a device waits for passes of a product frame since its last
  // partial film was taken.
  enum class Urgent : std::uint8_t { kNo, kYes };

  // A product frame's partial films.
  struct ProductFilms {
    // What its devices hand their films over to; null before Rendering and
    // after Finished.
    device::PartialFilms* UMBRA_NULLABLE films = nullptr;
    // When its last partial film went, or its render started.
    std::chrono::steady_clock::time_point last;
    // See Handing, Due and Urgent.
    Handing handing = Handing::kNo;
    Due due = Due::kNo;
    Urgent urgent = Urgent::kNo;

    // Whether what is handed over is to go: the devices were asked for it,
    // T having passed, or one waits for passes.
    [[nodiscard]] bool IsWanted() const {
      return handing == Handing::kAsked || urgent == Urgent::kYes;
    }
  };

  // Waits for the `index`th product's film in flight, if any, and gives
  // whether its devices have handed over passes since: its last film is
  // then due, and said so. Once none is, or the feeds stop, the product
  // frame's partial films are done with. A film the films' thread is
  // sending is waited for even once the feeds stop: it reads the partial
  // films and the render buffers in place, which the caller frees once
  // this returns false. Its send ends promptly then, since a run's
  // connection is closed, or read, as its feeds stop.
  [[nodiscard]] bool IsLastFilmDue(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // Has a device waiting in a feed other than the `index`th's look at the
  // board again: that feed has just been given passes.
  void NudgeBesides(std::size_t index) UMBRA_REQUIRES(mutex_);

  // Makes the feeds and the films' schedules of the frame syncing up to
  // the `index`th product.
  void GrowNext(std::size_t index) UMBRA_REQUIRES(mutex_);

  // A feed of the `index`th product, on its frame's `board`, which gives
  // nothing once the feeds are stopped.
  [[nodiscard]] std::unique_ptr<NodeFeed> NewFeed(
      std::size_t index, const std::shared_ptr<FeedBoard>& board)
      UMBRA_REQUIRES(mutex_);

  // The time, as the clock tells it.
  [[nodiscard]] std::chrono::steady_clock::time_point Now() const {
    return (*clock_)();
  }

  // Says the film of the `index`th product of the frame is due.
  void PostReady(std::size_t index) UMBRA_EXCLUDES(mutex_);

  // A film the coordinator let go: its product frame, and what its
  // devices hand their films over to. AwaitGranted alone makes one, whole,
  // and `films` is never null, so it has no default.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): made whole
  struct Granted {
    ProductFrame product;
    device::PartialFilms* films;
  };

  // The films' thread: sends each film the coordinator lets go, until the
  // feeds stop. Once a film is out, the next is due at once when a device
  // handed its film over while it went.
  void SendFilms() UMBRA_EXCLUDES(mutex_);

  // Waits for a film the coordinator lets go, and marks it as sending:
  // T runs again from now, when the film is taken, and the devices may be
  // asked for the next while it goes. None once the feeds stop.
  [[nodiscard]] std::optional<Granted> AwaitGranted() UMBRA_EXCLUDES(mutex_);

  // The index of a product whose film the coordinator let go; none when
  // there is none.
  [[nodiscard]] std::optional<std::size_t> FirstGranted() const
      UMBRA_REQUIRES(mutex_);

  // The mark of `when`, on the clock of the films' sends.
  [[nodiscard]] Mark MarkAt(std::chrono::steady_clock::time_point when) const
      UMBRA_REQUIRES(mutex_);

  // A film is going out from now.
  void StartSending() UMBRA_EXCLUDES(mutex_);

  // The film going out is out: its time counts into the films' clock.
  void EndSending() UMBRA_EXCLUDES(mutex_);

  // Takes what the devices handed over of `product` from `partial`, merged,
  // and sends it, its planes where they lie, as a send the films' clock
  // counts.
  void SendTaken(device::PartialFilms& partial, ProductFrame product);

  // Takes what the devices handed over of `product` from `partial`, merged,
  // and sends it, its planes where they lie.
  void SendMerged(device::PartialFilms& partial, ProductFrame product);

  // The passes received and not yet taken by a device, in every feed.
  [[nodiscard]] std::uint64_t AtHand() const UMBRA_REQUIRES(mutex_);

  Outbox* outbox_;
  const Clock* clock_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // T: how often it sends a partial film of a product frame, as the last
  // block received gave it.
  std::chrono::duration<double> film_interval_ UMBRA_GUARDED_BY(mutex_) =
      kFirstFilmInterval;
  // The frame rendering.
  std::uint32_t frame_ UMBRA_GUARDED_BY(mutex_) = 0;
  // One per product of the frame, in their order.
  std::vector<std::unique_ptr<NodeFeed>> feeds_ UMBRA_GUARDED_BY(mutex_);
  // What its feeds, and those of the frame syncing, hold, which a device
  // whose feed holds nothing looks at.
  std::shared_ptr<FeedBoard> board_ UMBRA_GUARDED_BY(mutex_) =
      std::make_shared<FeedBoard>();
  std::shared_ptr<FeedBoard> next_board_ UMBRA_GUARDED_BY(mutex_) =
      std::make_shared<FeedBoard>();
  // The frame prepared, which syncs, and its feeds so far, in its
  // products' order.
  std::uint32_t next_frame_ UMBRA_GUARDED_BY(mutex_) = 0;
  std::vector<std::unique_ptr<NodeFeed>> next_ UMBRA_GUARDED_BY(mutex_);
  std::vector<ProductFilms> next_films_ UMBRA_GUARDED_BY(mutex_);
  // The devices that fit the frame: the passes at hand below which it
  // asks.
  std::uint32_t fit_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The passes received for each, in the same order.
  std::vector<std::uint64_t> given_ UMBRA_GUARDED_BY(mutex_);
  // See Asking.
  Asking asking_ UMBRA_GUARDED_BY(mutex_) = Asking::kNo;
  // Whether the frame is committed, before which it asks for nothing.
  enum class Commit : std::uint8_t { kPending, kDone };
  Commit commit_ UMBRA_GUARDED_BY(mutex_) = Commit::kPending;
  // One per product of the frame, in their order.
  std::vector<ProductFilms> films_ UMBRA_GUARDED_BY(mutex_);
  // Whether the feeds have stopped, after which no film is sent.
  enum class Stopped : std::uint8_t { kNo, kYes };
  Stopped stopped_ UMBRA_GUARDED_BY(mutex_) = Stopped::kNo;
  // Whether the render node leaves, after which no feed hands out a pass.
  enum class Leaving : std::uint8_t { kNo, kYes };
  Leaving leaving_ UMBRA_GUARDED_BY(mutex_) = Leaving::kNo;
  // The time films have spent going out, those sent whole; and since when
  // the one going out goes, if one does. Real time: what a device waits.
  std::chrono::steady_clock::duration sent_time_ UMBRA_GUARDED_BY(mutex_){};
  std::optional<std::chrono::steady_clock::time_point> sending_since_
      UMBRA_GUARDED_BY(mutex_);
  // See film_wait().
  std::chrono::steady_clock::duration film_wait_ UMBRA_GUARDED_BY(mutex_){};
  // Signalled when films_ or stopped_ changes; waits on mutex_ itself.
  std::condition_variable_any films_changed_;
  // The films' thread; last, so that it starts once the rest is made.
  std::jthread sender_;
};

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_FRAME_FEEDS_H_
