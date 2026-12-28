// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feeds ask for passes and send their partial films.
// src/network/service/frame_feeds.h says what the feeds are. Within the render
// node's run, they take steps 4 to 6 of src/network/service/render_node.cc, and
// count the film wait and the aside wait of step 8.
//
// The way of a partial film. Each product frame has at most one film on its
// way. Due says where it stands:
//
//             a device handed over,       the coordinator
//             and a film is wanted        node grants it
//       kNo ───────────────────▶ kAsked ───────────────▶ kGranted
//        ▲                         ▲                         │
//        │ otherwise               │ the next film is        │ the films'
//        │                         │ wanted, and has passes  │ thread takes it
//        └─────────────────────────┴─────── kSending ◀───────┘
//
// A film is wanted when T has passed and the devices were asked for their
// films, or when a device waits for passes. Both marks are cleared as a film is
// taken. At the end of a product, what is left goes as its last film, wanted or
// not.
//
// Three rules keep the devices from waiting for a send, and lose no film:
//
// 1. Nobody waits for the network or for a film with the feeds' lock held. One
//    lock guards all that the feeds know, and every device needs it before and
//    after each batch. So:
//    a. A thread posts a request or a kFilmReady once it has let go of the
//       lock.
//    b. The films' thread merges and sends a film without the lock.
//    c. To learn how many passes the devices have handed over, a thread reads a
//       count that takes no film's lock (PartialFilms::HandedOver).
// 2. A product frame keeps its partial films until its last film is out.
//    Finished waits for the film on its way, if any. A frame begins only once
//    every product of the frame before has finished.
// 3. The count of rule 1c may be a moment old. It may miss passes that a device
//    is handing over right now. It never holds passes that a film has already
//    taken. So:
//    a. No film is lost. Each device looks at the count itself, under the lock,
//       once its own hand-over is done (ReadyIfHandedOver, HandedOverWaiting).
//       If a film is due already, that film is taken later, and holds the
//       device's passes. If a film is being sent, the films' thread looks at
//       the count again once that film is out.
//    b. No film is said to be ready for passes that are already sent. A film is
//       said to be ready only when none is on its way. And the films' thread
//       empties the films before it says, under the lock, that a film is out.
//    c. Finished looks once every device has left the product. No hand-over is
//       in progress then, so its count is exact.

#include "frame_feeds.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "film_waits.h"
#include "node_guidance.h"
#include "outbox.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

void FrameFeeds::Prepare(base::quantity::FrameIndex frame) {
  const std::scoped_lock lock(mutex_);
  next_frame_ = frame;
  next_.clear();
  next_film_feeds_.clear();
  next_board_ = std::make_shared<contract::pass::FeedBoard>();
}

void FrameFeeds::Begin(base::quantity::FrameIndex frame,
                       base::quantity::ProductCount products) {
  const std::scoped_lock lock(mutex_);
  UMBRA_ASSERT(std::ranges::none_of(film_feeds_,
                                    [](const PartialFilmFeed& feed) {
                                      return feed.due == Due::kSending;
                                    }),
               "a frame begins once every product of the frame before has "
               "Finished, which waits for its film sending: the films' "
               "thread would read freed partial films");
  frame_ = frame;
  std::erase_if(guidances_, [frame](const auto& guidance) {
    return guidance.first < frame;
  });
  feeds_.clear();
  film_feeds_.clear();
  board_ = std::make_shared<contract::pass::FeedBoard>();
  if (frame == next_frame_) {
    feeds_ = std::move(next_);
    film_feeds_ = std::move(next_film_feeds_);
    board_ = std::exchange(next_board_,
                           std::make_shared<contract::pass::FeedBoard>());
  }
  next_.clear();
  next_film_feeds_.clear();
  for (base::quantity::ProductIndex product(
           static_cast<std::uint32_t>(feeds_.size()));
       product.Position() < products.Value(); ++product) {
    feeds_.push_back(NewFeed(product, board_));
  }
  film_feeds_.resize(feeds_.size());
  given_.assign(feeds_.size(), base::quantity::PassCount());
  zones_.assign(feeds_.size(), std::nullopt);
  asking_ = Asking::kNo;
  commit_ = Commit::kPending;
  fit_ = 0;
  waits_.NewFrame();
}

void FrameFeeds::Committed(std::uint32_t fit) {
  {
    const std::scoped_lock lock(mutex_);
    commit_ = Commit::kDone;
    fit_ = fit;
    // The devices render the frame from now, so T runs from here.
    StartFilmClocks();
  }
  AskIfDue();
}

void FrameFeeds::StartFilmClocks() {
  const auto now = Now();
  for (PartialFilmFeed& feed : film_feeds_) {
    feed.last = now;
  }
}

namespace {

// Whether `block` may join the blocks of its product, whose zone is `zone`,
// none before the first block. An empty block ends the product, whatever its
// zone. Another block has to be of the zone of the first, since the devices
// render the whole image.
bool IsOfZone(const std::optional<contract::product::Zone>& zone,
              const protocol::PassBlock& block) {
  return block.passes.IsEmpty() || !zone.has_value() || *zone == block.zone;
}

}  // namespace

void FrameFeeds::Give(const protocol::PassBlock& block) {
  {
    const std::scoped_lock lock(mutex_);
    film_interval_ = block.film_interval;
    // A render node is handed each pass of a product frame once. A block
    // that takes the count past 32 bits is thus no block of that frame.
    if (block.product.frame != frame_ ||
        block.product.product.Position() >= feeds_.size() ||
        block.passes.size().Value() >
            std::numeric_limits<std::uint32_t>::max() -
                given_.at(block.product.product.Position()).Value() ||
        !IsOfZone(zones_.at(block.product.product.Position()), block)) {
      UMBRA_LOG_DEBUG(kCluster, "a block of frame {}, product {} dropped",
                      block.product.frame, block.product.product);
      return;
    }
    if (block.passes.IsEmpty()) {
      feeds_.at(block.product.product.Position())->blocks().Give(block.passes);
      return;
    }
    // A guided frame's first block comes once its learning phase is over,
    // after the commit. The devices render from then, so T runs from here.
    if (std::ranges::all_of(given_, [](base::quantity::PassCount given) {
          return given == base::quantity::PassCount();
        })) {
      StartFilmClocks();
    }
    given_.at(block.product.product.Position()) += block.passes.size();
    zones_.at(block.product.product.Position()) = block.zone;
    asking_ = Asking::kNo;
    feeds_.at(block.product.product.Position())->blocks().Give(block.passes);
    NudgeBesides(block.product.product);
  }
  AskIfDue();
}

FilmWaits::Mark FrameFeeds::SendMark() const {
  const std::scoped_lock lock(mutex_);
  return waits_.MarkAt(std::chrono::steady_clock::now());
}

void FrameFeeds::WaitedSince(const FilmWaits::Mark& start, WaitKind kind) {
  const std::scoped_lock lock(mutex_);
  waits_.Waited(start, std::chrono::steady_clock::now(), kind);
}

std::chrono::steady_clock::duration FrameFeeds::film_wait() const {
  const std::scoped_lock lock(mutex_);
  return waits_.film_wait();
}

std::chrono::steady_clock::duration FrameFeeds::aside_wait() const {
  const std::scoped_lock lock(mutex_);
  return waits_.aside_wait();
}

protocol::NodeHeartbeat FrameFeeds::Heartbeat() const {
  const std::scoped_lock lock(mutex_);
  protocol::NodeHeartbeat heartbeat{
      .frame = frame_,
      .finished = {},
      .devices = {},
      .sampled_disk = std::nullopt,
      .sampled_network = std::nullopt,
  };
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    heartbeat.finished.push_back(feed->finished());
  }
  return heartbeat;
}

void FrameFeeds::Announced(base::quantity::FrameIndex frame,
                           protocol::FrameGuiding guiding) {
  const std::scoped_lock lock(mutex_);
  if (frame >= frame_) {
    GuidanceOf(frame).Announce(guiding);
  }
  if (frame <= frame_) {
    return;
  }
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    feed->blocks().Give({});
  }
}

void FrameFeeds::Learn(const protocol::LearnRound& round) {
  const std::scoped_lock lock(mutex_);
  if (round.frame < frame_) {
    UMBRA_LOG_DEBUG(kCluster, "a round of frame {} dropped", round.frame);
    return;
  }
  GuidanceOf(round.frame).Learn(round);
}

void FrameFeeds::Field(protocol::FieldMessage field) {
  const std::scoped_lock lock(mutex_);
  if (field.frame < frame_) {
    UMBRA_LOG_DEBUG(kCluster, "a field of frame {} dropped", field.frame);
    return;
  }
  GuidanceOf(field.frame).Field(std::move(field));
}

contract::pass::FrameGuidance* UMBRA_NULLABLE FrameFeeds::Guidance() {
  const std::scoped_lock lock(mutex_);
  return &GuidanceOf(next_frame_);
}

NodeGuidance& FrameFeeds::GuidanceOf(base::quantity::FrameIndex frame) {
  std::unique_ptr<NodeGuidance>& guidance = guidances_[frame];
  if (guidance == nullptr) {
    guidance = std::make_unique<NodeGuidance>(frame, *outbox_);
    if (leaving_ == Leaving::kYes || stopped_ == Stopped::kYes) {
      guidance->Stop();
    }
  }
  return *guidance;
}

void FrameFeeds::Leave() {
  const std::scoped_lock lock(mutex_);
  for (const auto& [frame, guidance] : guidances_) {
    guidance->Stop();
  }
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    feed->blocks().Leave();
  }
  for (const std::unique_ptr<NodeFeed>& feed : next_) {
    feed->blocks().Leave();
  }
  leaving_ = Leaving::kYes;
}

void FrameFeeds::Lost(base::quantity::ProductIndex index,
                      const contract::film::LostPasses& lost) {
  protocol::PassesLost message{
      .product = {},
      .ranges = {},
      .finished = lost.finished,
  };
  {
    const std::scoped_lock lock(mutex_);
    message.product = {.frame = frame_, .product = index};
    const std::optional<contract::product::Zone> zone =
        index.Position() < zones_.size() ? zones_.at(index.Position())
                                         : std::nullopt;
    if (zone.has_value()) {
      message.ranges = contract::film::ZonePasses(*zone, lost.ranges);
    }
  }
  UMBRA_LOG_DEBUG(kCluster, "lost: frame {}, product {}, {} passes",
                  message.product.frame, message.product.product,
                  lost.ranges.passes());
  // A device's thread calls this as its render fails. The outbox's thread
  // sends the message, so the device waits on no send.
  outbox_->Post(
      [message = std::move(message)](transport::Connection& connection) {
        return protocol::Send(connection, message);
      });
}

void FrameFeeds::Waiting(base::quantity::ProductIndex index) {
  const std::scoped_lock lock(mutex_);
  if (index.Position() < film_feeds_.size()) {
    film_feeds_.at(index.Position()).urgent = Urgent::kYes;
  }
}

void FrameFeeds::HandedOverWaiting(base::quantity::ProductIndex index) {
  {
    const std::scoped_lock lock(mutex_);
    if (index.Position() >= film_feeds_.size()) {
      return;
    }
    PartialFilmFeed& feed = film_feeds_.at(index.Position());
    feed.urgent = Urgent::kYes;
    if (feed.films == nullptr || feed.due != Due::kNo ||
        feed.films->HandedOver() == base::quantity::PassCount()) {
      return;
    }
    feed.due = Due::kAsked;
  }
  PostReady(index);
}

void FrameFeeds::Stop() {
  {
    const std::scoped_lock lock(mutex_);
    for (const auto& [frame, guidance] : guidances_) {
      guidance->Stop();
    }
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

void FrameFeeds::Grant(protocol::ProductFrame product) {
  {
    const std::scoped_lock lock(mutex_);
    if (product.frame != frame_ ||
        product.product.Position() >= film_feeds_.size() ||
        film_feeds_.at(product.product.Position()).due != Due::kAsked) {
      UMBRA_LOG_DEBUG(kCluster, "a grant of frame {}, product {} dropped",
                      product.frame, product.product);
      return;
    }
    film_feeds_.at(product.product.Position()).due = Due::kGranted;
  }
  films_changed_.notify_all();
}

void FrameFeeds::AfterBatch(base::quantity::ProductIndex index) {
  const std::scoped_lock lock(mutex_);
  PartialFilmFeed& feed = film_feeds_.at(index.Position());
  if (feed.films == nullptr || feed.handing == Handing::kAsked ||
      Now() - feed.last < film_interval_) {
    return;
  }
  feed.handing = Handing::kAsked;
  feed.films->Ask();
}

void FrameFeeds::ReadyIfHandedOver(base::quantity::ProductIndex index) {
  {
    const std::scoped_lock lock(mutex_);
    PartialFilmFeed& feed = film_feeds_.at(index.Position());
    if (feed.films == nullptr || !feed.IsWanted() || feed.due != Due::kNo ||
        feed.films->HandedOver() == base::quantity::PassCount()) {
      return;
    }
    feed.due = Due::kAsked;
  }
  PostReady(index);
}

void FrameFeeds::AskIfDue() {
  base::quantity::FrameIndex frame;
  {
    const std::scoped_lock lock(mutex_);
    if (commit_ == Commit::kPending || asking_ == Asking::kWaiting ||
        AtHand().Value() >= fit_) {
      return;
    }
    asking_ = Asking::kWaiting;
    frame = frame_;
  }
  // This often runs on a device's thread, between two batches. The
  // outbox's thread sends the request, so the device waits on no send.
  outbox_->Post([frame](transport::Connection& connection) {
    return protocol::Send(connection, protocol::PassRequest{.frame = frame});
  });
}

contract::pass::PassFeed* UMBRA_NULLABLE
FrameFeeds::FeedOf(base::quantity::ProductIndex index) {
  const std::scoped_lock lock(mutex_);
  GrowNext(index);
  return next_.at(index.Position()).get();
}

contract::product::FilmSchedule& FrameFeeds::Rendering(
    base::quantity::ProductIndex index, contract::pass::PartialFilms& films) {
  // The frame syncing calls this as it prepares the product. The schedule
  // belongs to the next frame until Begin.
  const std::scoped_lock lock(mutex_);
  GrowNext(index);
  next_film_feeds_.at(index.Position()) = {
      .films = &films,
      .last = Now(),
      .handing = Handing::kNo,
      .due = Due::kNo,
  };
  return *next_.at(index.Position());
}

void FrameFeeds::Finished(base::quantity::ProductIndex index) {
  // Waits for the film in flight, if any. Then says a last film is due, of
  // what was handed over since, until nothing more is.
  while (IsLastFilmDue(index)) {
    PostReady(index);
  }
}

bool FrameFeeds::IsLastFilmDue(base::quantity::ProductIndex index) {
  const std::scoped_lock lock(mutex_);
  if (index.Position() >= film_feeds_.size() ||
      film_feeds_.at(index.Position()).films == nullptr) {
    return false;
  }
  while ((stopped_ == Stopped::kNo &&
          film_feeds_.at(index.Position()).due != Due::kNo) ||
         film_feeds_.at(index.Position()).due == Due::kSending) {
    films_changed_.wait(mutex_);
  }
  PartialFilmFeed& feed = film_feeds_.at(index.Position());
  if (stopped_ == Stopped::kYes ||
      feed.films->HandedOver() == base::quantity::PassCount()) {
    feed.films = nullptr;
    return false;
  }
  feed.due = Due::kAsked;
  return true;
}

void FrameFeeds::NudgeBesides(base::quantity::ProductIndex index) {
  for (std::size_t other = 0; other < feeds_.size(); ++other) {
    if (other != index.Position()) {
      feeds_.at(other)->blocks().Nudge();
    }
  }
}

void FrameFeeds::GrowNext(base::quantity::ProductIndex index) {
  for (base::quantity::ProductIndex product(
           static_cast<std::uint32_t>(next_.size()));
       product <= index; ++product) {
    next_.push_back(NewFeed(product, next_board_));
  }
  if (next_film_feeds_.size() <= index.Position()) {
    next_film_feeds_.resize(index.Position() + 1);
  }
}

std::unique_ptr<NodeFeed> FrameFeeds::NewFeed(
    base::quantity::ProductIndex index,
    const std::shared_ptr<contract::pass::FeedBoard>& board) {
  auto feed = std::make_unique<NodeFeed>(*this, index, board);
  if (stopped_ == Stopped::kYes) {
    feed->blocks().Stop();
  } else if (leaving_ == Leaving::kYes) {
    feed->blocks().Leave();
  }
  return feed;
}

void FrameFeeds::PostReady(base::quantity::ProductIndex index) {
  protocol::ProductFrame product{};
  {
    const std::scoped_lock lock(mutex_);
    product = {.frame = frame_, .product = index};
  }
  outbox_->Post([product](transport::Connection& connection) {
    return protocol::Send(connection, protocol::FilmReady{.product = product});
  });
}

void FrameFeeds::SendFilms() {
  base::thread::ConfigureThread("films");
  while (const std::optional<Granted> granted = AwaitGranted()) {
    SendTaken(*granted);
    const base::quantity::ProductIndex index = granted->product.product;
    bool next_due = false;
    {
      const std::scoped_lock lock(mutex_);
      PartialFilmFeed& sent = film_feeds_.at(index.Position());
      UMBRA_ASSERT(sent.due == Due::kSending && sent.films == granted->films,
                   "while a film is sending, Finished waits for it and no "
                   "frame begins, so its product still reads the partial "
                   "films it was taken from");
      next_due = sent.IsWanted() &&
                 granted->films->HandedOver() > base::quantity::PassCount();
      sent.due = next_due ? Due::kAsked : Due::kNo;
    }
    films_changed_.notify_all();
    if (next_due) {
      PostReady(index);
    }
  }
}

std::optional<FrameFeeds::Granted> FrameFeeds::AwaitGranted() {
  const std::scoped_lock lock(mutex_);
  while (stopped_ == Stopped::kNo && !FirstGranted().has_value()) {
    films_changed_.wait(mutex_);
  }
  const std::optional<base::quantity::ProductIndex> index = FirstGranted();
  if (stopped_ == Stopped::kYes || !index.has_value()) {
    return std::nullopt;
  }
  PartialFilmFeed& feed = film_feeds_.at(index->Position());
  contract::pass::PartialFilms* const UMBRA_NULLABLE partial = feed.films;
  UMBRA_ASSERT(partial != nullptr,
               "a film is granted only while due, and Finished lets its "
               "partial films go while one is due only once the feeds "
               "stop, after which none is taken");
  feed.due = Due::kSending;
  feed.last = Now();
  feed.handing = Handing::kNo;
  feed.urgent = Urgent::kNo;
  return Granted{
      .product =
          {
              .frame = frame_,
              .product = *index,
          },
      .zone = zones_.at(index->Position()).value_or(contract::product::Zone{}),
      .films = &*partial,
  };
}

std::optional<base::quantity::ProductIndex> FrameFeeds::FirstGranted() const {
  const auto found = std::ranges::find_if(
      film_feeds_, [](const auto& feed) { return feed.due == Due::kGranted; });
  if (found == film_feeds_.end()) {
    return std::nullopt;
  }
  // The film feeds lie in their products' order, so a feed's position is
  // its product's index.
  return base::quantity::ProductIndex(
      static_cast<std::uint32_t>(found - film_feeds_.begin()));
}

void FrameFeeds::StartSending() {
  const std::scoped_lock lock(mutex_);
  waits_.StartSending(std::chrono::steady_clock::now());
}

void FrameFeeds::EndSending() {
  const std::scoped_lock lock(mutex_);
  waits_.EndSending(std::chrono::steady_clock::now());
}

void FrameFeeds::SendTaken(const Granted& granted) {
  StartSending();
  SendMerged(granted);
  EndSending();
}

void FrameFeeds::SendMerged(const Granted& granted) {
  const protocol::ProductFrame product = granted.product;
  const auto send = [&](const contract::film::FilmBuffers& film,
                        const contract::film::PassRanges& ranges) {
    UMBRA_LOG_DEBUG(kCluster, "film: frame {}, product {}, {} passes",
                    product.frame, product.product, ranges.passes());
    if (auto sent = outbox_->SendFilm(protocol::FilmSender(
            product, contract::film::ZonePasses(granted.zone, ranges),
            film.counts, film.vars));
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the film of frame {}, product {} not sent: {}",
                      product.frame, product.product, sent.error().message());
    }
  };
  static_cast<void>(granted.films->Take(send));
}

base::quantity::PassTotal FrameFeeds::AtHand() const {
  base::quantity::PassTotal at_hand;
  for (std::size_t feed = 0; feed < feeds_.size(); ++feed) {
    const base::quantity::PassCount taken = feeds_.at(feed)->blocks().taken();
    const base::quantity::PassCount given = given_.at(feed);
    if (given > taken) {
      at_hand += base::quantity::TotalOf(given - taken);
    }
  }
  return at_hand;
}

contract::film::PassBatch NodeFeed::Take(base::quantity::PassCount size) {
  owner_->AskIfDue();
  const contract::film::PassBatch batch = blocks_.Take(size);
  owner_->AskIfDue();
  return batch;
}

namespace {

// What a device does before its feed waits, wrapped for FrameFeeds. It
// marks the film due before the device hands it over, so the hand-over
// finds it wanted. It marks it again once the device has handed it over:
// see HandedOverWaiting. Then it marks where the wait began, on the clock
// of the films' sends. The part of the wait that a film spent going out
// counts as the film wait, or as the aside wait for a device that stepped
// aside (src/network/service/film_waits.h).
class Waiting final : public contract::pass::FeedIdle {
 public:
  // The wait of a device of the `index`th product, for `kind`.
  Waiting(FrameFeeds& owner UMBRA_LIFETIME_CAPTURE_BY_THIS,
          base::quantity::ProductIndex index,
          contract::pass::FeedIdle& idle UMBRA_LIFETIME_CAPTURE_BY_THIS,
          WaitKind kind)
      : owner_(&owner), index_(index), idle_(&idle), kind_(kind) {}
  void BeforeWait() override {
    owner_->Waiting(index_);
    idle_->BeforeWait();
    owner_->HandedOverWaiting(index_);
    if (!start_.has_value()) {
      start_ = owner_->SendMark();
    }
  }

  // Tells the owner how long the device waited, if it waited.
  void Done() const {
    if (start_.has_value()) {
      owner_->WaitedSince(*start_, kind_);
    }
  }

 private:
  FrameFeeds* owner_;
  base::quantity::ProductIndex index_;
  contract::pass::FeedIdle* idle_;
  WaitKind kind_;
  // Where the wait began, if it began.
  std::optional<FilmWaits::Mark> start_;
};

}  // namespace

contract::film::PassBatch NodeFeed::TakeOrIdle(base::quantity::PassCount size,
                                               contract::pass::FeedIdle& idle) {
  owner_->AskIfDue();
  Waiting waiting(*owner_, index_, idle, WaitKind::kForPasses);
  const contract::film::PassBatch batch = blocks_.TakeOrIdle(size, waiting);
  waiting.Done();
  owner_->AskIfDue();
  return batch;
}

contract::pass::AfterRefusal NodeFeed::AwaitChange(
    contract::pass::FeedIdle& idle) {
  owner_->AskIfDue();
  Waiting waiting(*owner_, index_, idle, WaitKind::kAside);
  const contract::pass::AfterRefusal after = blocks_.AwaitChange(waiting);
  waiting.Done();
  owner_->AskIfDue();
  return after;
}

void NodeFeed::AfterBatch() { owner_->AfterBatch(index_); }

void NodeFeed::Lost(const contract::film::LostPasses& lost) {
  owner_->Lost(index_, lost);
}

void NodeFeed::AfterHandOver() { owner_->ReadyIfHandedOver(index_); }

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
