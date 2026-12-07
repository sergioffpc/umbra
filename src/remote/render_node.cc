// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node serves its coordinator's run. What it does, and the
// messages it exchanges, are in include/umbra/remote/render_node.h.
//
// 1. Wait for the run, open the stage with the feeds of FrameFeeds as its
//    products' passes, timing the load, and join with its identity; wait
//    to be accepted. A stage that does not open, or whose layers cannot be
//    digested, leaves the run instead (kLeave). The first frame announced
//    is the run's frame in progress, synced straight from the load.
// 2. On a thread of its own, the frames: the calling thread hands it each
//    frame announced. It syncs the first frame announced, its feeds
//    prepared, so that the stage's products take theirs as they sync.
//    Then for each frame: check its products against those the sync gave
//    (a mismatch sends kLeave and ends the run), begin its feeds, commit it
//    on the stage, say so with each device's fit, sync the next frame of
//    the run, if any, while the devices render this one, then finish it,
//    which returns once every product has rendered and sent its last film.
//    Then wait for the next frame's announcement, which must be the frame
//    synced. A sync that fails is reported only once its frame is
//    announced, so that it does not cut short the frame rendering.
// 3. Meanwhile, on the calling thread, hand each block received to its
//    product frame's feed, and have a device that waits in another feed,
//    holding nothing, leave it for this one (remote::FeedBoard): an empty
//    block ends its own feed alone, the product folded whole; and a frame
//    announced ends every feed of the frame before, if the devices are
//    still on it. A commit that cannot be sent is the connection's
//    failure, which this thread sees.
// 4. Each feed is a BlockFeed, which asks for nothing itself: FrameFeeds
//    decides, before and after each batch a device takes, whether the
//    passes at hand, received and not yet taken, have fallen below the
//    devices that fit the frame, and asks then, one request at a time. The
//    feeds of the frame synced ahead, and its partial films' schedules, are
//    made as its products ask for them while it syncs, and replace the
//    frame's as it begins; T runs from its commit.
// 5. Each feed is also its product frame's FilmSchedule. After each batch
//    a device renders, once T, that of the last block received, every
//    product's alike, has passed since the product frame's last
//    partial film, it asks the devices to hand their films over (swap and
//    zero); once the first has, it says a film is due (kFilmReady), once
//    per film. The calling
//    thread receives the coordinator's kFilmSend, and the films' thread
//    then takes what the devices handed over by then, merged
//    (device::PartialFilms), and sends it from the merged planes, where
//    they lie, through the Outbox, so that block requests go out between
//    its chunks; the devices render on meanwhile. T runs again from the
//    take, so the next film may be asked for while this one goes; one
//    handed over meanwhile is said due as soon as this one is out. A
//    device about to wait for passes makes its product frame's film
//    urgent, due at once, before it hands its film over, and again once
//    it has: the take of a film let go in between clears the urgency, yet
//    takes nothing the device hands over after it, which would otherwise
//    stay unsent while the device waits for passes the coordinator keeps
//    until that film comes.
// 6. Once every device has left a product frame, the frame's thread waits
//    for the film in flight, if any, then has what was handed over since,
//    if anything, go the same way, as the product frame's last film.
// 7. Every kHeartbeatInterval of the clock, a thread of its own posts a
//    heartbeat through the Outbox: the frame, and the passes each of its
//    feeds' devices have rendered so far (PassFeed::Rendered).
// 8. Once a frame is finished, the frame's thread waits for the next
//    announcement, then posts the frame's figures (kFigures): the stage's
//    of the frame finished last, each device's by its name, its waits for
//    passes summed with the wait from the finish to the announcement, the
//    feeds' film wait, its peak RSS, and its machine's state over the span
//    from the frame's sync on, a SystemMeter started as the sync starts.
//    A device waiting for passes marks, once its film is handed over, the
//    time films had spent going out so far; as it is given passes, the
//    time they spent since is its film wait. As the run ends (kEnd), the
//    last frame's figures go the same way, and the render node waits for
//    the coordinator to close; a clean leave carries them in its kLeave.

#include "umbra/remote/render_node.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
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
#include "umbra/core/system_figures.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/blocks.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/frame_summary.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;
using ::umbra::cluster::ReceiveStatus;

// How long a Receive waits before the service looks at its frame again.
constexpr std::chrono::milliseconds kPoll{250};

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
  void Prepare(std::uint32_t frame) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    next_frame_ = frame;
    next_.clear();
    next_films_.clear();
    next_board_ = std::make_shared<FeedBoard>();
  }

  // Begins frame `frame`, prepared last, of `products` products, whose
  // feeds replace the last frame's, which no device takes from any more;
  // asks for nothing until Committed.
  void Begin(std::uint32_t frame, std::size_t products) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    UMBRA_ASSERT(std::ranges::none_of(films_,
                                      [](const ProductFilms& films) {
                                        return films.due == Due::kSending;
                                      }),
                 "a frame begins once every product of the frame before has "
                 "Finished, which waits for its film sending: the films' "
                 "thread would read freed partial films");
    frame_ = frame;
    feeds_.clear();
    films_.clear();
    board_ = std::make_shared<FeedBoard>();
    if (frame == next_frame_) {
      feeds_ = std::move(next_);
      films_ = std::move(next_films_);
      board_ = std::exchange(next_board_, std::make_shared<FeedBoard>());
    }
    next_.clear();
    next_films_.clear();
    while (feeds_.size() < products) {
      feeds_.push_back(NewFeed(feeds_.size(), board_));
    }
    films_.resize(feeds_.size());
    given_.assign(feeds_.size(), 0);
    asking_ = Asking::kNo;
    commit_ = Commit::kPending;
    fit_ = 0;
    film_wait_ = {};
  }

  // The frame is committed on every device, `fit` of which fit it: asks
  // for its first passes, unless none did.
  void Committed(std::uint32_t fit) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      commit_ = Commit::kDone;
      fit_ = fit;
      // The devices render the frame from now: T runs from here.
      const auto now = Now();
      for (ProductFilms& films : films_) {
        films.last = now;
      }
    }
    AskIfDue();
  }

  // Takes `block`, from the coordinator: its T is the render node's from
  // now on, for every product frame; its passes join its product frame's
  // feed, reopening it if its devices had left it, and a device that waits
  // in another feed with none at hand leaves it for this one; an empty
  // block ends its feed alone. The passes of a block of another frame are
  // dropped.
  void Give(const PassBlock& block) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      film_interval_ = block.film_interval;
      if (block.product.frame != frame_ ||
          block.product.product >= feeds_.size()) {
        UMBRA_LOG_DEBUG(kCluster, "a block of frame {}, product {} dropped",
                        block.product.frame, block.product.product);
        return;
      }
      if (block.passes.IsEmpty()) {
        feeds_.at(block.product.product)->blocks().Give(block.passes);
        return;
      }
      given_.at(block.product.product) += block.passes.size();
      asking_ = Asking::kNo;
      feeds_.at(block.product.product)->blocks().Give(block.passes);
      NudgeBesides(block.product.product);
    }
    AskIfDue();
  }

  // An instant on the clock of the films' sends: when it was, and the
  // time films had spent going out by then.
  struct Mark {
    std::chrono::steady_clock::time_point when;
    std::chrono::steady_clock::duration sending{};
  };

  // Now, on the clock of the films' sends.
  [[nodiscard]] Mark SendMark() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return MarkAt(std::chrono::steady_clock::now());
  }

  // A device waited for passes from `start` until now: the time a film
  // went out meanwhile counts into the frame's film wait.
  void WaitedSince(const Mark& start) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    const Mark now = MarkAt(std::chrono::steady_clock::now());
    film_wait_ += now.sending - start.sending;
  }

  // The time the devices waited for passes, since the frame began, while a
  // film was going out, summed over the devices.
  [[nodiscard]] std::chrono::steady_clock::duration film_wait() const
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return film_wait_;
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

  // Frame `frame` is announced: the frame begun last, when it is older,
  // has no pass left for the render node, which the coordinator has moved
  // on from, so each of its feeds ends, and its devices leave it once they
  // have rendered what they hold.
  void Announced(std::uint32_t frame) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (frame <= frame_) {
      return;
    }
    for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
      feed->blocks().Give({.first = 0, .end = 0});
    }
  }

  // The render node leaves: every feed, those of the frame syncing and
  // those made from now on included, hands out nothing more, but its
  // devices finish the batch each holds, and the films of what they
  // rendered go as each product frame ends.
  void Leave() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
      feed->blocks().Leave();
    }
    for (const std::unique_ptr<NodeFeed>& feed : next_) {
      feed->blocks().Leave();
    }
    leaving_ = Leaving::kYes;
  }

  // A device of the `index`th product is about to wait for passes: the
  // product frame's next film is due as soon as it holds a pass, T or not,
  // since the devices that wait render nothing more of it meanwhile.
  void Waiting(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (index < films_.size()) {
      films_.at(index).urgent = Urgent::kYes;
    }
  }

  // A device of the `index`th product about to wait for passes has handed
  // its film over: as Waiting, and says the film due now if no film of
  // the product frame is due yet, else leaves it to the film's thread once
  // that film is out. A film let go between Waiting and the hand-over
  // took nothing of it, and cleared the urgency as it was taken.
  void HandedOverWaiting(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (index >= films_.size()) {
        return;
      }
      ProductFilms& films = films_.at(index);
      films.urgent = Urgent::kYes;
      if (films.films == nullptr || films.due != Due::kNo ||
          films.films->HandedOver() == 0) {
        return;
      }
      films.due = Due::kAsked;
    }
    PostReady(index);
  }

  // Ends every feed at once, those of the frame syncing and those made
  // from now on included: the devices take nothing more, and a film
  // waiting to be let go is not sent.
  void Stop() UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
        feed->blocks().Stop();
      }
      for (const std::unique_ptr<NodeFeed>& feed : next_) {
        feed->blocks().Stop();
      }
      stopped_ = Stopped::kYes;
    }
    films_changed_.notify_all();
  }

  // The coordinator lets the render node send its film of `product`, which
  // the films' thread then sends. A grant of no film due is dropped.
  void Grant(ProductFrame product) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (product.frame != frame_ || product.product >= films_.size() ||
          films_.at(product.product).due != Due::kAsked) {
        UMBRA_LOG_DEBUG(kCluster, "a grant of frame {}, product {} dropped",
                        product.frame, product.product);
        return;
      }
      films_.at(product.product).due = Due::kGranted;
    }
    films_changed_.notify_all();
  }

  // A device has rendered a batch of the `index`th product: asks the
  // devices to hand their films over once T has passed since its last
  // partial film, and none is asked for yet.
  void AfterBatch(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    ProductFilms& films = films_.at(index);
    if (films.films == nullptr || films.handing == Handing::kAsked ||
        Now() - films.last < film_interval_) {
      return;
    }
    films.handing = Handing::kAsked;
    films.films->Ask();
  }

  // Says the `index`th product's film is due, when the devices have handed
  // a pass over since they were asked and no film of it is due yet.
  void ReadyIfHandedOver(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      ProductFilms& films = films_.at(index);
      if (films.films == nullptr || !films.IsWanted() ||
          films.due != Due::kNo || films.films->HandedOver() == 0) {
        return;
      }
      films.due = Due::kAsked;
    }
    PostReady(index);
  }

  // Asks for passes when the frame is committed, no request is waiting,
  // and the passes at hand are fewer than the devices that fit it.
  void AskIfDue() UMBRA_EXCLUDES(mutex_) {
    std::uint32_t frame = 0;
    {
      const std::scoped_lock lock(mutex_);
      if (commit_ == Commit::kPending || asking_ == Asking::kWaiting ||
          AtHand() >= fit_) {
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
    GrowNext(index);
    return next_.at(index).get();
  }

  device::FilmSchedule& Rendering(std::size_t index,
                                  device::PartialFilms& films) override
      UMBRA_EXCLUDES(mutex_) {
    // Called as the frame syncing prepares the product: its schedule is the
    // next frame's until Begin.
    const std::scoped_lock lock(mutex_);
    GrowNext(index);
    next_films_.at(index) = {
        .films = &films,
        .last = Now(),
        .handing = Handing::kNo,
        .due = Due::kNo,
    };
    return *next_.at(index);
  }

  void Finished(std::size_t index) override UMBRA_EXCLUDES(mutex_) {
    // The film in flight, if any, then the last, of what was handed over
    // since, if anything.
    while (IsLastFilmDue(index)) {
      PostReady(index);
    }
  }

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
  [[nodiscard]] bool IsLastFilmDue(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (index >= films_.size() || films_.at(index).films == nullptr) {
      return false;
    }
    while ((stopped_ == Stopped::kNo && films_.at(index).due != Due::kNo) ||
           films_.at(index).due == Due::kSending) {
      films_changed_.wait(mutex_);
    }
    ProductFilms& films = films_.at(index);
    if (stopped_ == Stopped::kYes || films.films->HandedOver() == 0) {
      films.films = nullptr;
      return false;
    }
    films.due = Due::kAsked;
    return true;
  }

  // Has a device waiting in a feed other than the `index`th's look at the
  // board again: that feed has just been given passes.
  void NudgeBesides(std::size_t index) UMBRA_REQUIRES(mutex_) {
    for (std::size_t other = 0; other < feeds_.size(); ++other) {
      if (other != index) {
        feeds_.at(other)->blocks().Nudge();
      }
    }
  }

  // Makes the feeds and the films' schedules of the frame syncing up to
  // the `index`th product.
  void GrowNext(std::size_t index) UMBRA_REQUIRES(mutex_) {
    while (next_.size() <= index) {
      next_.push_back(NewFeed(next_.size(), next_board_));
    }
    if (next_films_.size() <= index) {
      next_films_.resize(index + 1);
    }
  }

  // A feed of the `index`th product, on its frame's `board`, which gives
  // nothing once the feeds are stopped.
  [[nodiscard]] std::unique_ptr<NodeFeed> NewFeed(
      std::size_t index, const std::shared_ptr<FeedBoard>& board)
      UMBRA_REQUIRES(mutex_) {
    auto feed = std::make_unique<NodeFeed>(*this, index, board);
    if (stopped_ == Stopped::kYes) {
      feed->blocks().Stop();
    } else if (leaving_ == Leaving::kYes) {
      feed->blocks().Leave();
    }
    return feed;
  }

  // The time, as the clock tells it.
  [[nodiscard]] std::chrono::steady_clock::time_point Now() const {
    return (*clock_)();
  }

  // Says the film of the `index`th product of the frame is due.
  void PostReady(std::size_t index) UMBRA_EXCLUDES(mutex_) {
    ProductFrame product{.frame = 0, .product = 0};
    {
      const std::scoped_lock lock(mutex_);
      product = {.frame = frame_, .product = static_cast<std::uint32_t>(index)};
    }
    if (auto sent = outbox_->Post([product](cluster::Connection& connection) {
          return Send(connection, FilmReady{.product = product});
        });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "a film not said due: {}",
                      sent.error().message());
    }
  }

  // A film the coordinator let go: its product frame, and what its
  // devices hand their films over to.
  struct Granted {
    ProductFrame product;
    device::PartialFilms* films;
  };

  // The films' thread: sends each film the coordinator lets go, until the
  // feeds stop. Once a film is out, the next is due at once when a device
  // handed its film over while it went.
  void SendFilms() UMBRA_EXCLUDES(mutex_) {
    core::ConfigureThread("films");
    while (const std::optional<Granted> granted = AwaitGranted()) {
      SendTaken(*granted->films, granted->product);
      const std::size_t index = granted->product.product;
      bool next_due = false;
      {
        const std::scoped_lock lock(mutex_);
        ProductFilms& sent = films_.at(index);
        UMBRA_ASSERT(sent.due == Due::kSending && sent.films == granted->films,
                     "while a film is sending, Finished waits for it and no "
                     "frame begins, so its product still reads the partial "
                     "films it was taken from");
        next_due = sent.IsWanted() && granted->films->HandedOver() > 0;
        sent.due = next_due ? Due::kAsked : Due::kNo;
      }
      films_changed_.notify_all();
      if (next_due) {
        PostReady(index);
      }
    }
  }

  // Waits for a film the coordinator lets go, and marks it as sending:
  // T runs again from now, when the film is taken, and the devices may be
  // asked for the next while it goes. None once the feeds stop.
  [[nodiscard]] std::optional<Granted> AwaitGranted() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    while (stopped_ == Stopped::kNo && !FirstGranted().has_value()) {
      films_changed_.wait(mutex_);
    }
    const std::optional<std::size_t> index = FirstGranted();
    if (stopped_ == Stopped::kYes || !index.has_value()) {
      return std::nullopt;
    }
    ProductFilms& films = films_.at(*index);
    device::PartialFilms* const UMBRA_NULLABLE partial = films.films;
    UMBRA_ASSERT(partial != nullptr,
                 "a film is granted only while due, and Finished lets its "
                 "partial films go while one is due only once the feeds "
                 "stop, after which none is taken");
    films.due = Due::kSending;
    films.last = Now();
    films.handing = Handing::kNo;
    films.urgent = Urgent::kNo;
    return Granted{
        .product =
            {
                .frame = frame_,
                .product = static_cast<std::uint32_t>(*index),
            },
        .films = &*partial,
    };
  }

  // The index of a product whose film the coordinator let go; none when
  // there is none.
  [[nodiscard]] std::optional<std::size_t> FirstGranted() const
      UMBRA_REQUIRES(mutex_) {
    const auto found = std::ranges::find_if(
        films_, [](const auto& films) { return films.due == Due::kGranted; });
    return found == films_.end() ? std::nullopt
                                 : std::optional(static_cast<std::size_t>(
                                       found - films_.begin()));
  }

  // The mark of `when`, on the clock of the films' sends.
  [[nodiscard]] Mark MarkAt(std::chrono::steady_clock::time_point when) const
      UMBRA_REQUIRES(mutex_) {
    return {
        .when = when,
        .sending = sent_time_ + (sending_since_.has_value()
                                     ? when - *sending_since_
                                     : std::chrono::steady_clock::duration{}),
    };
  }

  // A film is going out from now.
  void StartSending() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    sending_since_ = std::chrono::steady_clock::now();
  }

  // The film going out is out: its time counts into the films' clock.
  void EndSending() UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (sending_since_.has_value()) {
      sent_time_ += std::chrono::steady_clock::now() - *sending_since_;
      sending_since_.reset();
    }
  }

  // Takes what the devices handed over of `product` from `partial`, merged,
  // and sends it, its planes where they lie, as a send the films' clock
  // counts.
  void SendTaken(device::PartialFilms& partial, ProductFrame product) {
    StartSending();
    SendMerged(partial, product);
    EndSending();
  }

  // Takes what the devices handed over of `product` from `partial`, merged,
  // and sends it, its planes where they lie.
  void SendMerged(device::PartialFilms& partial, ProductFrame product) {
    const auto send = [&](const device::FilmBuffers& film,
                          const device::PassRanges& ranges) {
      UMBRA_LOG_DEBUG(kCluster, "film: frame {}, product {}, {} passes",
                      product.frame, product.product, ranges.passes());
      if (auto sent = outbox_->SendFilm(
              FilmSender(product, ranges, film.counts, film.vars));
          !sent.has_value()) {
        UMBRA_LOG_DEBUG(kCluster,
                        "the film of frame {}, product {} not sent: {}",
                        product.frame, product.product, sent.error().message());
      }
    };
    static_cast<void>(partial.Take(send));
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

device::PassBatch NodeFeed::Take(std::uint32_t size) {
  owner_->AskIfDue();
  const device::PassBatch batch = blocks_.Take(size);
  owner_->AskIfDue();
  return batch;
}

device::PassBatch NodeFeed::TakeOrIdle(std::uint32_t size,
                                       device::FeedIdle& idle) {
  // Says the film due before the device hands it over, so that the hand-over
  // finds it wanted, and again once it has: see HandedOverWaiting.
  // It also marks where the wait began, once the film is handed over, on
  // the clock of the films' sends, so that the part of the wait a film of
  // the render node's spent going out counts as a wait for it.
  class Waiting final : public device::FeedIdle {
   public:
    Waiting(FrameFeeds& owner, std::size_t index, device::FeedIdle& idle)
        : owner_(&owner), index_(index), idle_(&idle) {}
    void BeforeWait() override {
      owner_->Waiting(index_);
      idle_->BeforeWait();
      owner_->HandedOverWaiting(index_);
      if (!start_.has_value()) {
        start_ = owner_->SendMark();
      }
    }

    // Where the wait began, if it did.
    [[nodiscard]] const std::optional<FrameFeeds::Mark>& start() const
        UMBRA_LIFETIMEBOUND {
      return start_;
    }

   private:
    FrameFeeds* owner_;
    std::size_t index_;
    device::FeedIdle* idle_;
    std::optional<FrameFeeds::Mark> start_;
  };
  owner_->AskIfDue();
  Waiting waiting(*owner_, index_, idle);
  const device::PassBatch batch = blocks_.TakeOrIdle(size, waiting);
  if (waiting.start().has_value()) {
    owner_->WaitedSince(*waiting.start());
  }
  owner_->AskIfDue();
  return batch;
}

void NodeFeed::AfterBatch() { owner_->AfterBatch(index_); }

void NodeFeed::AfterHandOver() { owner_->ReadyIfHandedOver(index_); }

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

// The products of `paths`, as a line names them.
std::string ListOf(std::span<const std::string> paths) {
  std::string list;
  for (const std::string& path : paths) {
    list += list.empty() ? path : ", " + path;
  }
  return list.empty() ? "none" : list;
}

// How the frames have gone so far: rendering; or the render node left the
// run, having sent its films, cleanly or failing.
enum class FrameState : std::uint8_t { kRendering, kLeft, kFailed };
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

// The frames of a run on the render node: the calling thread receives the
// coordinator's messages, hands the blocks to the feeds and the frames
// announced to a thread of its own, which goes through them on the stage,
// one synced ahead.
class FrameService {
 public:
  // Renders the frames of `run`, announced on `connection`, on `stage`, its
  // products' passes from `feeds`, judging the coordinator's silence on
  // `clock`; all outlive it.
  // It leaves the run cleanly once `leave` is requested.
  // NOLINTNEXTLINE(readability-function-size): the service's inputs.
  FrameService(cluster::Connection& connection UMBRA_LIFETIME_CAPTURE_BY_THIS,
               Outbox& outbox UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RunMessage& run UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const RenderNode& node UMBRA_LIFETIME_CAPTURE_BY_THIS,
               NodeStage& stage UMBRA_LIFETIME_CAPTURE_BY_THIS,
               FrameFeeds& feeds UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::stop_token leave)
      : connection_(&connection),
        outbox_(&outbox),
        run_(&run),
        node_(&node),
        stage_(&stage),
        feeds_(&feeds),
        silence_(clock),
        leave_(std::move(leave)) {}

  // Receives and acts on the coordinator's messages until the run ends.
  [[nodiscard]] RunEnd Run() {
    rendering_.emplace([this] {
      core::ConfigureThread("frame");
      Frames();
    });
    while (true) {
      if (const auto ended = Step()) {
        return End(*ended);
      }
    }
  }

 private:
  // Receives the next message, if one arrives within kPoll, and acts on
  // it; gives how the run ends, when it does: kCoordinatorLost, the
  // connection closed, once the coordinator has been silent for kSilence.
  [[nodiscard]] std::optional<RunEnd> Step() {
    if (leave_.stop_requested()) {
      StartLeaving("it was asked to stop");
    }
    const auto received = connection_->Receive(kPoll);
    if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
      if (const auto left = Left()) {
        return left;
      }
      UMBRA_LOG_WARNING(kCluster, "Lost the coordinator");
      return RunEnd::kCoordinatorLost;
    }
    const std::optional<RunEnd> left = Left();
    if (!left.has_value() && IsSilent(received->status)) {
      return RunEnd::kCoordinatorLost;
    }
    if (received->status == ReceiveStatus::kMessage && !left.has_value()) {
      if (const auto ended = Handle(received->kind, received->payload)) {
        return ended;
      }
    }
    if (!left.has_value()) {
      std::this_thread::yield();
      return std::nullopt;
    }
    return AwaitClose(*left);
  }

  // Whether the coordinator, as a receive of `status` heard it, has been
  // silent for kSilence: then it is lost, said so, and the connection
  // closed. A message heard restarts the silence.
  [[nodiscard]] bool IsSilent(ReceiveStatus status) {
    if (status == ReceiveStatus::kMessage) {
      silence_.Heard();
      return false;
    }
    if (!silence_.IsLong()) {
      return false;
    }
    UMBRA_LOG_WARNING(kCluster, "Lost the coordinator: it was silent for {} s",
                      kSilence.count());
    connection_->Close();
    return true;
  }

  // The render node has left, its leave sent, which ends the run as
  // `left`: the coordinator closes the connection once it has read the
  // leave, which a close of this end's would drop. One that does not
  // within kSilence is not waited for. Gives `left` once the run ends.
  [[nodiscard]] std::optional<RunEnd> AwaitClose(RunEnd left) {
    const auto now = std::chrono::steady_clock::now();
    if (!left_at_.has_value()) {
      left_at_ = now;
    } else if (now - *left_at_ > kSilence) {
      connection_->Close();
      return left;
    }
    return std::nullopt;
  }

  // The run has ended, the last frame's figures posted: the coordinator
  // closes the connection once it has read them, which a close of this
  // end's could drop. One that does not within kSilence is not waited for.
  void AwaitCoordinatorClose() {
    const auto until = std::chrono::steady_clock::now() + kSilence;
    while (std::chrono::steady_clock::now() < until) {
      const auto received = connection_->Receive(kPoll);
      if (!received.has_value() || received->status == ReceiveStatus::kClosed) {
        return;
      }
    }
    connection_->Close();
  }

  // How the run ends once the frames' thread has left it, saying so; none
  // while it renders.
  [[nodiscard]] std::optional<RunEnd> Left() const {
    switch (State()) {
      case FrameState::kRendering:
        return std::nullopt;
      case FrameState::kLeft:
        return RunEnd::kLeft;
      case FrameState::kFailed:
        return RunEnd::kFailed;
    }
    UMBRA_UNREACHABLE("a FrameState is one of its enumerators");
  }

  // Has the render node leave the run cleanly for `reason`: its feeds hand
  // out no more passes, its devices finish their batches, the films of
  // what they rendered go, and the frames' thread then says it leaves
  // (kLeave). Once only.
  void StartLeaving(std::string reason) UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (leaving_.has_value()) {
        return;
      }
      UMBRA_LOG_INFO(kCluster, "Leaving the run: {}", reason);
      leaving_ = std::move(reason);
    }
    feeds_->Leave();
    changed_.notify_all();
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
        return Announced(payload);
      case MessageKind::kStop:
        StartLeaving("the coordinator asked it to stop");
        return std::nullopt;
      case MessageKind::kHeartbeat:
        // The coordinator is there; its heartbeat says nothing more.
        return std::nullopt;
      case MessageKind::kEnd:
        return RunEnd::kRunEnded;
      default:
        UMBRA_LOG_DEBUG(kCluster, "a {} message ignored",
                        cluster::MessageKindName(kind));
        return std::nullopt;
    }
  }

  // Hands the frame announced in `payload` to the frame's thread; gives
  // kFailed for a malformed one.
  [[nodiscard]] std::optional<RunEnd> Announced(
      std::span<const std::byte> payload) {
    auto frame = ReadFrame(payload);
    if (!frame.has_value() || frame->frame >= run_->time_codes.size()) {
      UMBRA_LOG_WARNING(kCluster, "A malformed frame from the coordinator");
      connection_->Close();
      return RunEnd::kFailed;
    }
    feeds_->Announced(frame->frame);
    {
      const std::scoped_lock lock(mutex_);
      announced_.push_back(*std::move(frame));
    }
    changed_.notify_all();
    return std::nullopt;
  }

  // The next frame announced, waiting for it; none once the run ends, or
  // the render node leaves.
  [[nodiscard]] std::optional<FrameAnnouncement> NextAnnounced()
      UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    while (announced_.empty() && ended_ == Ended::kNo &&
           !leaving_.has_value()) {
      changed_.wait(mutex_);
    }
    if (announced_.empty() || leaving_.has_value()) {
      return std::nullopt;
    }
    FrameAnnouncement next = std::move(announced_.front());
    announced_.erase(announced_.begin());
    return next;
  }

  // On the frame's thread: syncs the first frame announced, then, for each
  // frame, checks its products, commits it, syncs the next frame of the
  // run while it renders, finishes it and waits for the next announcement.
  // A failure, or a mismatch of products, ends the frames: the calling
  // thread ends the run.
  //
  // Once a frame is finished, its figures go as it ends: with the next
  // announcement, or the run's end, or with the leave of a render node
  // that leaves cleanly. Its devices waited for work from its finish to
  // its end.
  void Frames() {
    auto announced = NextAnnounced();
    if (!announced.has_value()) {
      SayLeaving(std::nullopt);
      return;
    }
    // The products of the frame synced next, or why its sync failed.
    std::expected<std::vector<std::string>, core::Error> synced =
        Sync(announced->frame);
    while (true) {
      if (!IsRenderable(*announced, synced)) {
        return;
      }
      const std::uint32_t number = announced->frame;
      if (auto rendered = Render(number, synced->size());
          !rendered.has_value()) {
        LeaveFailed(std::format("it failed to render frame {}", number),
                    std::string(rendered.error().message()));
        return;
      }
      announced = AwaitNextReporting(number);
      if (!announced.has_value()) {
        return;
      }
      if (announced->frame != number + 1) {
        Fail(std::format("Frame {} announced after frame {}", announced->frame,
                         number));
        return;
      }
      synced = std::move(next_);
    }
  }

  // Frame `number` is finished: waits for the next announcement, and gives
  // it, then sends the frame's figures; none once the run ends, or the
  // render node leaves, after which the figures went as the run ended, or
  // with the leave.
  [[nodiscard]] std::optional<FrameAnnouncement> AwaitNextReporting(
      std::uint32_t number) {
    const auto finished = std::chrono::steady_clock::now();
    std::optional<FrameAnnouncement> announced = NextAnnounced();
    RenderNodeFigures figures =
        FiguresOf(number, std::chrono::steady_clock::now() - finished);
    if (announced.has_value() || !IsLeaving()) {
      PostFigures(std::move(figures));
    } else {
      SayLeaving(std::move(figures));
    }
    return announced;
  }

  // Whether frame `announced`, whose sync gave `synced`, can render: it
  // synced, and its products are those announced. Otherwise leaves the
  // run, saying why.
  [[nodiscard]] bool IsRenderable(
      const FrameAnnouncement& announced,
      const std::expected<std::vector<std::string>, core::Error>& synced) {
    if (!synced.has_value()) {
      LeaveFailed(std::format("it failed to sync frame {}", announced.frame),
                  std::string(synced.error().message()));
      return false;
    }
    if (*synced != announced.products) {
      Leave(std::format(
          "frame {}'s products differ: the render node evaluates {}, the "
          "coordinator announced {}",
          announced.frame, ListOf(*synced), ListOf(announced.products)));
      return false;
    }
    return true;
  }

  // Syncs frame `number` on the host, its feeds prepared, and gives its
  // products.
  [[nodiscard]] std::expected<std::vector<std::string>, core::Error> Sync(
      std::uint32_t number) {
    feeds_->Prepare(number);
    next_span_.emplace();
    return stage_->SyncFrame(run_->time_codes.at(number));
  }

  // The figures of frame `number`, finished, whose devices then waited
  // `tail` for it to end; the load with the first frame's.
  [[nodiscard]] RenderNodeFigures FiguresOf(
      std::uint32_t number, std::chrono::steady_clock::duration tail) {
    const render::FrameStatistics stage = stage_->FrameFigures();
    RenderNodeFigures figures;
    figures.frame = number;
    if (load_ == Load::kToSend) {
      figures.load = stage_->LoadFigures();
      load_ = Load::kSent;
    }
    figures.sync = stage.sync;
    figures.commit = stage.commit.time;
    for (std::size_t index = 0; index < node_->devices.size(); ++index) {
      figures.devices.push_back(
          DeviceFiguresOf(stage, index, render::PhaseTime(tail)));
    }
    figures.film_wait = feeds_->film_wait();
    if (const auto link = connection_->link(); link.has_value()) {
      figures.send_buffer_ceiling = link->send_buffer_ceiling;
    }
    if (span_.has_value()) {
      figures.time = std::chrono::steady_clock::now() - span_->start;
      figures.system = span_->meter.Read();
    }
    figures.peak_rss_bytes = render::PeakRssBytes();
    figures.scene_file_system =
        std::string(core::NetworkFileSystemOf(run_->scene));
    return figures;
  }

  // The figures of the `index`th device of the render node over the frame
  // `stage` measured, whose devices waited `tail` from its finish to its
  // end: its commit and fit, as the stage measured them, or as it
  // committed when the stage measured nothing, and its render of each
  // product, its waits summed, the tail with them for a device that fit.
  [[nodiscard]] DeviceFigures DeviceFiguresOf(
      const render::FrameStatistics& stage, std::size_t index,
      render::PhaseTime tail) const {
    DeviceFigures device{
        .name = node_->devices.at(index).name,
        .fit = render::CommitFit::kFits,
        .commit = {},
        .products = {},
        .waiting = {},
    };
    if (index < committed_.size()) {
      device.fit = committed_.at(index).fit == DeviceFit::kFits
                       ? render::CommitFit::kFits
                       : render::CommitFit::kSatOut;
      device.commit.held_bytes = committed_.at(index).held_bytes;
    }
    const auto commit =
        std::ranges::find(stage.commit.by_device, device.name,
                          &render::DeviceCommitStatistics::name);
    if (commit != stage.commit.by_device.end()) {
      device.fit = commit->fit;
      device.commit = commit->figures;
    }
    if (device.fit == render::CommitFit::kSatOut) {
      return device;
    }
    for (const render::ProductStatistics& product : stage.products) {
      const auto rendered =
          std::ranges::find(product.render.devices, device.name,
                            &render::DeviceRenderStatistics::name);
      DeviceProductFigures& figures = device.products.emplace_back();
      if (rendered != product.render.devices.end()) {
        figures = {
            .passes = rendered->passes,
            .time = rendered->time,
            .waiting = rendered->waiting,
        };
      }
      device.waiting += figures.waiting;
    }
    device.waiting += tail;
    return device;
  }

  // Sends `figures` through the outbox, after what it holds.
  void PostFigures(RenderNodeFigures figures) {
    UMBRA_LOG_DEBUG(kCluster, "figures: frame {} sent", figures.frame);
    if (auto sent = outbox_->Post(
            [figures = std::move(figures)](cluster::Connection& connection) {
              return Send(connection, figures);
            });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the figures not sent: {}",
                      sent.error().message());
    }
  }

  // Renders frame `number`, synced, of `products` products: commits it on
  // the devices, says so, with its products' views, syncs the next frame of the
  // run, if any, into next_ while the devices render it, then finishes it, each
  // product's film sent as it is merged.
  [[nodiscard]] std::expected<void, core::Error> Render(std::uint32_t number,
                                                        std::size_t products) {
    span_ = std::move(next_span_);
    next_span_.reset();
    feeds_->Begin(number, products);
    const auto committed = stage_->CommitFrame();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
    committed_ = *committed;
    // The frame committed is still the one synced last: the next syncs
    // once it is said.
    std::vector<ProductView> views = stage_->Views();
    const auto fit = static_cast<std::uint32_t>(
        std::ranges::count(*committed, DeviceFit::kFits, &DeviceCommit::fit));
    // A commit that cannot be said is the connection's failure, which the
    // calling thread sees and ends the run for: the frame goes on until
    // then. The message is the post's own: while a film goes, the outbox
    // sends it later, from the films' thread, once this frame is gone.
    if (auto sent = outbox_->Post([message =
                                       CommittedFrame{
                                           .frame = number,
                                           .devices = *committed,
                                           .views = std::move(views),
                                       }](cluster::Connection& connection) {
          return Send(connection, message);
        });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the commit of frame {} not sent: {}", number,
                      sent.error().message());
    }
    feeds_->Committed(fit);
    next_ = std::unexpected(
        core::Error(core::ErrorCode::kInternal, "no frame synced ahead"));
    if (number + 1 < run_->time_codes.size()) {
      next_ = Sync(number + 1);
    }
    return stage_->FinishFrame();
  }

  // Leaves the run, for `reason`: says why (kLeave), and has the calling
  // thread end it.
  void Leave(const std::string& reason) {
    UMBRA_LOG_WARNING(kCluster, "Leaving the run: {}", reason);
    PostLeave({.reason = reason, .message = {}, .figures = {}});
    SetState(FrameState::kFailed);
  }

  // The render failed, for `reason`, as `message` says: the devices have
  // stopped, each after its batch, and the films of what they rendered
  // have gone, so the render node leaves the run, saying why, which the
  // run survives.
  void LeaveFailed(const std::string& reason, const std::string& message)
      UMBRA_EXCLUDES(mutex_) {
    {
      const std::scoped_lock lock(mutex_);
      if (ended_ == Ended::kYes) {
        UMBRA_LOG_DEBUG(kCluster, "after the run's end: {}: {}", reason,
                        message);
        return;
      }
    }
    UMBRA_LOG_WARNING(kCluster, "Leaving the run: {}: {}", reason, message);
    PostLeave({.reason = reason, .message = message, .figures = {}});
    SetState(FrameState::kFailed);
  }

  // Whether the render node leaves the run cleanly, which has not ended.
  [[nodiscard]] bool IsLeaving() const UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    return leaving_.has_value() && ended_ == Ended::kNo;
  }

  // Once the frames are done with, as the render node leaves cleanly:
  // says why (kLeave), its films sent, with `figures`, those of the frame
  // it leaves, if any, and has the calling thread end the run. Nothing when
  // it does not leave.
  void SayLeaving(std::optional<RenderNodeFigures> figures)
      UMBRA_EXCLUDES(mutex_) {
    std::string reason;
    {
      const std::scoped_lock lock(mutex_);
      if (!leaving_.has_value() || ended_ == Ended::kYes) {
        return;
      }
      reason = *leaving_;
    }
    PostLeave({
        .reason = std::move(reason),
        .message = {},
        .figures = std::move(figures),
    });
    SetState(FrameState::kLeft);
  }

  // Sends `leave` through the outbox, after what it holds.
  void PostLeave(NodeLeave leave) {
    if (auto sent = outbox_->Post(
            [leave = std::move(leave)](cluster::Connection& connection) {
              return Send(connection, leave);
            });
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}",
                      sent.error().message());
    }
  }

  // The frames failed, as `message` says: logs it and has the calling
  // thread end the run. Once the run has ended, a frame cut short by its
  // end is no failure: its message is only a debug line.
  void Fail(const std::string& message) UMBRA_EXCLUDES(mutex_) {
    const std::scoped_lock lock(mutex_);
    if (ended_ == Ended::kYes) {
      UMBRA_LOG_DEBUG(kCluster, "after the run's end: {}", message);
      return;
    }
    UMBRA_LOG_WARNING(kCluster, "{}", message);
    state_ = FrameState::kFailed;
  }

  // Ends the run as `how`: the feeds hand out nothing more, the frame's
  // thread waits for no announcement, and returns once its frame, if any,
  // has finished, and, for a run the coordinator ended, once the
  // coordinator has closed the connection, the last figures read.
  RunEnd End(RunEnd how) {
    feeds_->Stop();
    {
      const std::scoped_lock lock(mutex_);
      ended_ = Ended::kYes;
    }
    changed_.notify_all();
    rendering_.reset();
    if (how == RunEnd::kRunEnded) {
      AwaitCoordinatorClose();
    }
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

  // The span of a frame on the render node, from the start of its sync:
  // the state of the system over it, and its start.
  struct FrameSpan {
    core::SystemMeter meter;
    std::chrono::steady_clock::time_point start =
        std::chrono::steady_clock::now();
  };

  cluster::Connection* connection_;
  Outbox* outbox_;
  const RunMessage* run_;
  const RenderNode* node_;
  NodeStage* stage_;
  FrameFeeds* feeds_;
  // On the frame's thread alone: the spans of the frame rendering and of
  // the frame synced ahead, the commit of the frame rendering, each
  // device's, and whether the load has gone with a frame's figures.
  std::optional<FrameSpan> span_;
  std::optional<FrameSpan> next_span_;
  std::vector<DeviceCommit> committed_;
  enum class Load : std::uint8_t { kToSend, kSent };
  Load load_ = Load::kToSend;
  // How long the coordinator has been silent, its heartbeats included:
  // judged only when a receive found nothing waiting (see liveness.h).
  SilenceWatch silence_;
  // Requested when the render node is to leave the run.
  std::stop_token leave_;
  // When the calling thread found that the render node had left, its
  // leave sent: the time it waits for the coordinator to close runs from
  // then, on the steady clock, since a test's own may stand still.
  std::optional<std::chrono::steady_clock::time_point> left_at_;
  // The products of the frame synced ahead, or why its sync failed: the
  // frame's thread's alone.
  std::expected<std::vector<std::string>, core::Error> next_;
  // Guards everything below.
  mutable std::mutex mutex_;
  // Signalled when a frame is announced or the run ends; waits on mutex_
  // itself.
  std::condition_variable_any changed_;
  FrameState state_ UMBRA_GUARDED_BY(mutex_) = FrameState::kRendering;
  // The frames announced that the frame's thread has not taken yet.
  std::vector<FrameAnnouncement> announced_ UMBRA_GUARDED_BY(mutex_);
  // Whether the run has ended, after which no frame is announced.
  enum class Ended : std::uint8_t { kNo, kYes };
  Ended ended_ UMBRA_GUARDED_BY(mutex_) = Ended::kNo;
  // Why the render node leaves, once it does.
  std::optional<std::string> leaving_ UMBRA_GUARDED_BY(mutex_);
  // Goes through the frames; destroyed first.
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

// Leaves the run of the coordinator on `connection` before joining it, for
// `reason`, which it warns of: says why (kLeave) and closes the connection.
RunEnd LeaveBeforeJoining(cluster::Connection& connection,
                          const std::string& reason) {
  UMBRA_LOG_WARNING(kCluster, "Cannot take part in the run: {}", reason);
  if (auto sent =
          Send(connection,
               NodeLeave{.reason = reason, .message = {}, .figures = {}});
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "the leave not sent: {}", sent.error().message());
  }
  connection.Close();
  return RunEnd::kFailed;
}

// Joins the run `run` of the coordinator of `link`, whose control
// connection is open, as `node`, whose stage, of identity `identity`, took
// `load_time` to open, and waits to be accepted; gives how the run ends
// when it is not.
std::optional<RunEnd> Join(cluster::Link& link, const RenderNode& node,
                           const RunMessage& run,
                           render::StageIdentity identity,
                           std::chrono::nanoseconds load_time) {
  cluster::Connection& connection = *link.control;
  const NodeJoin join{
      .host = node.host,
      .devices = node.devices,
      .identity = std::move(identity),
      .load_time = load_time,
  };
  if (!Send(connection, join).has_value()) {
    return RunEnd::kCoordinatorLost;
  }
  if (const auto refused = AwaitAcceptance(connection)) {
    return refused;
  }
  UMBRA_LOG_INFO(kCluster, "Render node {} ({}) joined the run of {}",
                 link.session, node.host, run.scene);
  return std::nullopt;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): the run's inputs, each its own.
RunEnd ServeRun(cluster::Link& link, const RenderNode& node,
                const StageOpener& open, const Clock& clock,
                std::stop_token leave, const Clock& silence) {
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
  FrameFeeds feeds(outbox, clock);
  const auto start = clock();
  auto stage = open(run->scene, run->settings, feeds);
  const auto loaded = clock();
  if (!stage.has_value()) {
    return LeaveBeforeJoining(
        connection,
        std::format("cannot open {}: {}", run->scene, stage.error().message()));
  }
  auto identity = (*stage)->Identity();
  if (!identity.has_value()) {
    return LeaveBeforeJoining(
        connection, std::format("cannot digest the layers of {}: {}",
                                run->scene, identity.error().message()));
  }
  if (const auto refused = Join(
          link, node, *run, *std::move(identity),
          std::chrono::duration_cast<std::chrono::nanoseconds>(loaded - start));
      refused.has_value()) {
    return *refused;
  }
  // Beats while the run is served; stopped before the feeds and the outbox
  // it reads go.
  const std::jthread beating(Beat, std::ref(outbox), std::cref(feeds),
                             std::cref(clock));
  return FrameService(connection, outbox, *run, node, **stage, feeds, silence,
                      std::move(leave))
      .Run();
}

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END
