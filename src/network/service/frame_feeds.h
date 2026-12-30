// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The feeds of the frame that a render node renders, one per product frame. A
// product frame is one render product, an image file, at one frame. Its feed
// holds the passes that the coordinator node has handed out, until the devices
// take them (include/umbra/contract/pass/zone_feed.h). Two jobs are left, and
// this file does them: asking for more passes, and sending what the devices
// have rendered. include/umbra/network/service/render_node.h says when each is
// due.
//
// The problem. Both jobs cross the network, and a device that waits for the
// network renders nothing. But only the devices know when a job is due. They
// see the passes run low, and a film is whole only between two batches of its
// device.
//
// The solution. The devices decide, and other threads send. A device comes to
// its feed before and after each batch. It looks, under the feeds' one lock,
// whether something is due. If so, it leaves word, and goes on to its next
// batch:
//
//   what crosses          who decides               who sends it
//   a request for passes  a device, or the thread   the Outbox's thread
//                         that takes in a zone or
//                         sees the commit done
//   "a film is ready"     a device, or the thread   the Outbox's thread
//                         that ends a film or a
//                         product
//   a partial film        the coordinator node,     the films' thread
//                         which grants it
//
// The Outbox is the queue of what the render node sends
// (include/umbra/network/service/outbox.h). The films' thread belongs to
// FrameFeeds, and sends one film at a time.
//
// Two classes share the work. A NodeFeed is what the devices see of one product
// frame: its feed, and its FilmSchedule, which says when a film is due
// (include/umbra/contract/product/film_schedule.h). FrameFeeds holds the
// NodeFeeds of the frame, the lock and all that the feeds decide by.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "film_waits.h"
#include "node_guidance.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/pass/zone_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

class FrameFeeds;

// The feed of one product frame, as its devices see it. It holds the passes in
// a ZoneFeed. It tells FrameFeeds of each take and each batch, and FrameFeeds
// asks for passes and films.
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
        zones_(board_.get(), index) {}

  // Has a device that stepped aside wait until something changes, as ZoneFeed
  // does. It marks the film due before the wait, as TakeZone does.
  [[nodiscard]] contract::pass::AfterRefusal AwaitChange(
      contract::pass::FeedIdle& idle) override;

  // See ZoneFeed.
  void OnTakersChanged() override { zones_.OnTakersChanged(); }

  // Halts the render, as a failing device does: the devices take no more.
  void OnCounterStopped() override { zones_.Leave(); }

  // See ZoneFeed.
  [[nodiscard]] bool IsOver() const override { return zones_.IsOver(); }
  [[nodiscard]] bool IsStopping() const override;
  [[nodiscard]] base::quantity::ImageTilePassTotal WorkAtHand() const override;

  // Asks the devices for their device films once T has passed since the last
  // partial film was taken.
  void AfterBatch() override;

  // Says the film is due once a device has handed its device film over
  // since the devices were asked.
  void AfterHandOver() override;

  // Asks for zones when due, then takes a zone from the next one, as
  // ZoneFeed does. It waits for one when none is at hand, and asks again when
  // due. Before it waits, it marks the product frame's next film due as soon
  // as it holds a pass. `idle` hands the device film over. TryTakeZone takes
  // none unless one is at hand.
  [[nodiscard]] contract::pass::TakenZone TakeZone(
      contract::product::Zone image, const contract::pass::ZoneLimit& limit,
      contract::pass::FeedIdle& idle) override;
  [[nodiscard]] contract::pass::TakenZone TryTakeZone(
      const contract::pass::ZoneLimit& limit) override;

  // Counts the passes of `taken` as finished, as passes of image tiles.
  void Rendered(const contract::pass::TakenZone& taken) override;

  // The feed takes the passes a device loses back: it sends them to the
  // coordinator node, which hands them out again.
  [[nodiscard]] bool CanTakeBack() const override { return true; }

  // Sends `lost` to the coordinator node (kPassesLost).
  void Lost(const contract::film::LostPasses& lost) override;

  // The zones the feed holds.
  [[nodiscard]] contract::pass::ZoneFeed& zones() UMBRA_LIFETIMEBOUND {
    return zones_;
  }

  // The passes the feed's devices have finished so far, as passes of image
  // tiles.
  [[nodiscard]] base::quantity::ImageTilePassTotal finished() const;

 private:
  FrameFeeds* owner_;
  base::quantity::ProductIndex index_;
  // Shared by the frame's feeds, and kept by each. The feeds may outlive
  // the frame.
  std::shared_ptr<contract::pass::FeedBoard> board_;
  contract::pass::ZoneFeed zones_;
  // See finished(), as the raw number an atomic adds to. The order is
  // relaxed: the count serves the heartbeat, which publishes nothing else.
  std::atomic<std::uint64_t> finished_{0};
};

// The feeds of the frame the render node renders, one per product frame.
// FrameFeeds asks for their passes. It sends their partial films to the
// coordinator node through `outbox`, once the coordinator node grants each. A
// thread of its own, the films' thread, sends them. Thread-safe.
class FrameFeeds final : public contract::pass::ProductPasses {
 public:
  // Feeds that ask and send through `outbox`. They send a partial film of
  // each product frame every T of the last zone, as `clock` tells the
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

  // Prepares for frame `frame`, whose sync starts while the frame begun last
  // renders. From now until Begin, FeedOf makes and gives the feeds of `frame`,
  // one per product it is asked for.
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

  // Takes `taken` from the coordinator node:
  // - its T becomes the render node's T for every product frame, even when
  //   its passes are dropped;
  // - its passes join its product frame's feed, which reopens if its
  //   devices had left it;
  // - a device that waits in another feed, with none at hand, leaves that
  //   feed for this one;
  // - an empty zone ends its own feed alone.
  // The passes are dropped when the zone is of another frame or of no
  // product of the frame. They are dropped too when they take the product
  // frame's count past 32 bits (include/umbra/contract/film/film_layout.h).
  void Give(const protocol::HandedZone& taken) UMBRA_EXCLUDES(mutex_);

  // Now, on the clock of the films' sends.
  [[nodiscard]] FilmWaits::Mark SendMark() const UMBRA_EXCLUDES(mutex_);

  // Records that a device waited for passes, for `kind`, from `start` until now
  // (src/network/service/film_waits.h).
  void WaitedSince(const FilmWaits::Mark& start, WaitKind kind)
      UMBRA_EXCLUDES(mutex_);

  // The film wait of the frame so far (src/network/service/film_waits.h).
  [[nodiscard]] std::chrono::steady_clock::duration film_wait() const
      UMBRA_EXCLUDES(mutex_);

  // The aside wait of the frame so far (src/network/service/film_waits.h).
  [[nodiscard]] std::chrono::steady_clock::duration aside_wait() const
      UMBRA_EXCLUDES(mutex_);

  // The heartbeat: the frame, and the passes finished of each of its
  // products. It holds no product before the first frame begins.
  [[nodiscard]] protocol::NodeHeartbeat Heartbeat() const
      UMBRA_EXCLUDES(mutex_);

  // Records that frame `frame` is announced. When the frame begun last is
  // older, the coordinator node has moved on from it, and it has no pass left
  // for the render node. Each of its feeds then ends. Its devices leave it
  // once they have rendered what they hold.
  // The frame's guidance takes what `guiding` says of it.
  void Announced(base::quantity::FrameIndex frame,
                 protocol::FrameGuiding guiding) UMBRA_EXCLUDES(mutex_);

  // Hands `round`, a kLearn, to the guidance of its frame, and `field`, a
  // kField, likewise. One of a frame already ended is dropped.
  void Learn(const protocol::LearnRound& round) UMBRA_EXCLUDES(mutex_);
  void Field(protocol::FieldMessage field) UMBRA_EXCLUDES(mutex_);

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

  // Records that a device of the `index`th product is about to wait for passes.
  // The product frame's next film is then wanted whatever T says, and is due as
  // soon as a device has handed a pass over.
  void Waiting(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_);

  // Records that a device of the `index`th product, about to wait for passes,
  // has handed its device film over. Says that a film is due when it holds a
  // pass, unless one is due already. It also marks the next film as wanted
  // again, as Waiting did: a film taken between the two calls cleared the mark,
  // and holds nothing of this device.
  void HandedOverWaiting(base::quantity::ProductIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Ends every feed at once, including those of the frame syncing and those
  // made from now on. The devices take nothing more. A film that waits for its
  // grant is not sent.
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
  // Starts the film interval of every product of the frame now.
  void StartFilmClocks() UMBRA_REQUIRES(mutex_);

  [[nodiscard]] contract::pass::PassFeed* UMBRA_NULLABLE
  FeedOf(base::quantity::ProductIndex index) override UMBRA_EXCLUDES(mutex_);
  // The guidance of the frame prepared. Every frame has one: kFrame says
  // whether the frame is guided, and may come after the devices ask.
  [[nodiscard]] contract::pass::FrameGuidance* UMBRA_NULLABLE
  Guidance() override UMBRA_EXCLUDES(mutex_);

  contract::product::FilmSchedule& Rendering(
      base::quantity::ProductIndex index,
      contract::pass::PartialFilms& films) override UMBRA_EXCLUDES(mutex_);

  void Finished(base::quantity::ProductIndex index) override
      UMBRA_EXCLUDES(mutex_);

 private:
  // Whether a request waits for its zone.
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
    // When T last started: as the last partial film was taken, or as the
    // devices had committed the frame.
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

  // Waits until no partial film of the `index`th product is on its way. Then
  // gives whether the devices have handed passes over since:
  // - If they have, it marks the last film due, and the caller says so.
  // - If not, or once the feeds stop, it drops its pointer to the partial
  //   films, and the caller may free them.
  //
  // Even once the feeds stop, it waits for a film that the films' thread is
  // sending, since the send reads the partial films and the render buffers in
  // place. That send ends soon: the feeds stop when the connection is closed,
  // or still read at the other end.
  [[nodiscard]] bool IsLastFilmDue(base::quantity::ProductIndex index)
      UMBRA_EXCLUDES(mutex_);

  // Wakes the devices that wait in a feed other than the `index`th, which has
  // just been given passes. They look at the board again, and may go on to it.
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
  // The guidance of `frame`, made if it has none yet.
  [[nodiscard]] NodeGuidance& GuidanceOf(base::quantity::FrameIndex frame)
      UMBRA_REQUIRES(mutex_);
  [[nodiscard]] std::chrono::steady_clock::time_point Now() const {
    return (*clock_)();
  }

  // Says the film of the `index`th product of the frame is due (kFilmReady).
  void PostReady(base::quantity::ProductIndex index) UMBRA_EXCLUDES(mutex_);

  // A film the coordinator node granted: its product frame, the zone of its
  // zones, and what its devices hand their device films over to. Only
  // AwaitGranted makes one, whole, and `films` is never null, so no default.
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

  // Records that a film is going out from now.
  void StartSending() UMBRA_EXCLUDES(mutex_);

  // Records that the film going out is out. Its time counts into the films'
  // clock.
  void EndSending() UMBRA_EXCLUDES(mutex_);

  // Works as SendMerged, as a send the films' clock counts.
  void SendTaken(const Granted& granted);

  // Takes what the devices handed over of `granted`'s product, merged, and
  // sends it from its planes, where they lie, with the passes of its zone.
  void SendMerged(const Granted& granted);

  // The image tiles received and not yet taken by a device, over every feed.
  [[nodiscard]] base::quantity::ImageTileCount AtHand() const
      UMBRA_REQUIRES(mutex_);

  Outbox* outbox_;
  const protocol::Clock* clock_;
  // Guards everything below. Under it, the feeds give, end and read their
  // zone feeds, call a frame's guidance and log. So this lock comes before a
  // zone feed's and the board's (include/umbra/contract/pass/zone_feed.h),
  // the guidance's (node_guidance.h) and the log sink's
  // (include/umbra/base/diagnostic/log.h). The feeds let go of this lock
  // before they post to the outbox.
  mutable std::mutex mutex_;
  // T: how often a partial film of each product frame goes, as the last
  // zone received gave it.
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
  // The guidance of each frame from the one begun, by frame. A frame's is
  // made as it is prepared or announced, whichever comes first, and goes as
  // a later frame begins.
  std::map<base::quantity::FrameIndex, std::unique_ptr<NodeGuidance>> guidances_
      UMBRA_GUARDED_BY(mutex_);
  std::vector<std::unique_ptr<NodeFeed>> next_ UMBRA_GUARDED_BY(mutex_);
  std::vector<PartialFilmFeed> next_film_feeds_ UMBRA_GUARDED_BY(mutex_);
  // The devices that fit the frame. The feeds ask for a zone when fewer
  // image tiles are at hand.
  std::uint32_t fit_ UMBRA_GUARDED_BY(mutex_) = 0;
  // The image tiles received for each product of the frame, in their order.
  std::vector<base::quantity::ImageTileCount> given_ UMBRA_GUARDED_BY(mutex_);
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
  // The films' sends, and the devices' waits that overlapped them. Both
  // are in real time, as a device waits in real time.
  FilmWaits waits_ UMBRA_GUARDED_BY(mutex_);
  // Signalled when film_feeds_ or stopped_ changes. It waits on mutex_ itself.
  std::condition_variable_any films_changed_;
  // The films' thread. It is last, so it starts once the rest is made.
  std::jthread sender_;
};

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
