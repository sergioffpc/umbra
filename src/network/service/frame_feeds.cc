// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feeds ask for passes and send their partial films.
// src/network/service/frame_feeds.h says what the feeds are. Within the render
// node's run, they take steps 4 to 6 of src/network/service/render_node.cc, and
// the film wait of step 8.
//
// Two rules keep the devices from waiting on a send:
// 1. One lock guards all the feeds' state. A device's take holds it only to
//    read and update that state. A request for passes or a kFilmReady is
//    posted to the Outbox once the lock is released. The films' thread
//    sends a film with the lock released.
// 2. A product frame keeps its partial films until its last film is out.
//    Finished waits for the film in flight, if any. A frame begins only once
//    every product of the frame before has finished.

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

#include "outbox.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/blocks.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::service {

void FrameFeeds::Prepare(std::uint32_t frame) {
  const std::scoped_lock lock(mutex_);
  next_frame_ = frame;
  next_.clear();
  next_film_feeds_.clear();
  next_board_ = std::make_shared<contract::pass::FeedBoard>();
}

void FrameFeeds::Begin(std::uint32_t frame, std::size_t products) {
  const std::scoped_lock lock(mutex_);
  UMBRA_ASSERT(std::ranges::none_of(film_feeds_,
                                    [](const PartialFilmFeed& feed) {
                                      return feed.due == Due::kSending;
                                    }),
               "a frame begins once every product of the frame before has "
               "Finished, which waits for its film sending: the films' "
               "thread would read freed partial films");
  frame_ = frame;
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
  while (feeds_.size() < products) {
    feeds_.push_back(NewFeed(feeds_.size(), board_));
  }
  film_feeds_.resize(feeds_.size());
  given_.assign(feeds_.size(), 0);
  asking_ = Asking::kNo;
  commit_ = Commit::kPending;
  fit_ = 0;
  film_wait_ = {};
}

void FrameFeeds::Committed(std::uint32_t fit) {
  {
    const std::scoped_lock lock(mutex_);
    commit_ = Commit::kDone;
    fit_ = fit;
    // The devices render the frame from now, so T runs from here.
    const auto now = Now();
    for (PartialFilmFeed& feed : film_feeds_) {
      feed.last = now;
    }
  }
  AskIfDue();
}

void FrameFeeds::Give(const protocol::PassBlock& block) {
  {
    const std::scoped_lock lock(mutex_);
    film_interval_ = block.film_interval;
    // A render node is handed each pass of a product frame once. A block
    // that takes the count past 32 bits is thus no block of that frame.
    if (block.product.frame != frame_ ||
        block.product.product >= feeds_.size() ||
        block.passes.size() > std::numeric_limits<std::uint32_t>::max() -
                                  given_.at(block.product.product)) {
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

FrameFeeds::Mark FrameFeeds::SendMark() const {
  const std::scoped_lock lock(mutex_);
  return MarkAt(std::chrono::steady_clock::now());
}

void FrameFeeds::WaitedSince(const Mark& start) {
  const std::scoped_lock lock(mutex_);
  const Mark now = MarkAt(std::chrono::steady_clock::now());
  film_wait_ += now.sending - start.sending;
}

std::chrono::steady_clock::duration FrameFeeds::film_wait() const {
  const std::scoped_lock lock(mutex_);
  return film_wait_;
}

protocol::NodeHeartbeat FrameFeeds::Heartbeat() const {
  const std::scoped_lock lock(mutex_);
  protocol::NodeHeartbeat heartbeat{
      .frame = frame_,
      .finished = {},
      .devices = {},
  };
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    heartbeat.finished.push_back(feed->finished());
  }
  return heartbeat;
}

void FrameFeeds::Announced(std::uint32_t frame) {
  const std::scoped_lock lock(mutex_);
  if (frame <= frame_) {
    return;
  }
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    feed->blocks().Give({.first = 0, .end = 0});
  }
}

void FrameFeeds::Leave() {
  const std::scoped_lock lock(mutex_);
  for (const std::unique_ptr<NodeFeed>& feed : feeds_) {
    feed->blocks().Leave();
  }
  for (const std::unique_ptr<NodeFeed>& feed : next_) {
    feed->blocks().Leave();
  }
  leaving_ = Leaving::kYes;
}

void FrameFeeds::Waiting(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  if (index < film_feeds_.size()) {
    film_feeds_.at(index).urgent = Urgent::kYes;
  }
}

void FrameFeeds::HandedOverWaiting(std::size_t index) {
  {
    const std::scoped_lock lock(mutex_);
    if (index >= film_feeds_.size()) {
      return;
    }
    PartialFilmFeed& feed = film_feeds_.at(index);
    feed.urgent = Urgent::kYes;
    if (feed.films == nullptr || feed.due != Due::kNo ||
        feed.films->HandedOver() == 0) {
      return;
    }
    feed.due = Due::kAsked;
  }
  PostReady(index);
}

void FrameFeeds::Stop() {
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

void FrameFeeds::Grant(protocol::ProductFrame product) {
  {
    const std::scoped_lock lock(mutex_);
    if (product.frame != frame_ || product.product >= film_feeds_.size() ||
        film_feeds_.at(product.product).due != Due::kAsked) {
      UMBRA_LOG_DEBUG(kCluster, "a grant of frame {}, product {} dropped",
                      product.frame, product.product);
      return;
    }
    film_feeds_.at(product.product).due = Due::kGranted;
  }
  films_changed_.notify_all();
}

void FrameFeeds::AfterBatch(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  PartialFilmFeed& feed = film_feeds_.at(index);
  if (feed.films == nullptr || feed.handing == Handing::kAsked ||
      Now() - feed.last < film_interval_) {
    return;
  }
  feed.handing = Handing::kAsked;
  feed.films->Ask();
}

void FrameFeeds::ReadyIfHandedOver(std::size_t index) {
  {
    const std::scoped_lock lock(mutex_);
    PartialFilmFeed& feed = film_feeds_.at(index);
    if (feed.films == nullptr || !feed.IsWanted() || feed.due != Due::kNo ||
        feed.films->HandedOver() == 0) {
      return;
    }
    feed.due = Due::kAsked;
  }
  PostReady(index);
}

void FrameFeeds::AskIfDue() {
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
  // This often runs on a device's thread, between two batches. The
  // outbox's thread sends the request, so the device waits on no send.
  outbox_->Post([frame](transport::Connection& connection) {
    return protocol::Send(connection, protocol::PassRequest{.frame = frame});
  });
}

contract::pass::PassFeed* UMBRA_NULLABLE FrameFeeds::FeedOf(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  GrowNext(index);
  return next_.at(index).get();
}

contract::product::FilmSchedule& FrameFeeds::Rendering(
    std::size_t index, contract::pass::PartialFilms& films) {
  // The frame syncing calls this as it prepares the product. The schedule
  // belongs to the next frame until Begin.
  const std::scoped_lock lock(mutex_);
  GrowNext(index);
  next_film_feeds_.at(index) = {
      .films = &films,
      .last = Now(),
      .handing = Handing::kNo,
      .due = Due::kNo,
  };
  return *next_.at(index);
}

void FrameFeeds::Finished(std::size_t index) {
  // Waits for the film in flight, if any. Then says a last film is due, of
  // what was handed over since, until nothing more is.
  while (IsLastFilmDue(index)) {
    PostReady(index);
  }
}

bool FrameFeeds::IsLastFilmDue(std::size_t index) {
  const std::scoped_lock lock(mutex_);
  if (index >= film_feeds_.size() || film_feeds_.at(index).films == nullptr) {
    return false;
  }
  while ((stopped_ == Stopped::kNo && film_feeds_.at(index).due != Due::kNo) ||
         film_feeds_.at(index).due == Due::kSending) {
    films_changed_.wait(mutex_);
  }
  PartialFilmFeed& feed = film_feeds_.at(index);
  if (stopped_ == Stopped::kYes || feed.films->HandedOver() == 0) {
    feed.films = nullptr;
    return false;
  }
  feed.due = Due::kAsked;
  return true;
}

void FrameFeeds::NudgeBesides(std::size_t index) {
  for (std::size_t other = 0; other < feeds_.size(); ++other) {
    if (other != index) {
      feeds_.at(other)->blocks().Nudge();
    }
  }
}

void FrameFeeds::GrowNext(std::size_t index) {
  while (next_.size() <= index) {
    next_.push_back(NewFeed(next_.size(), next_board_));
  }
  if (next_film_feeds_.size() <= index) {
    next_film_feeds_.resize(index + 1);
  }
}

std::unique_ptr<NodeFeed> FrameFeeds::NewFeed(
    std::size_t index,
    const std::shared_ptr<contract::pass::FeedBoard>& board) {
  auto feed = std::make_unique<NodeFeed>(*this, index, board);
  if (stopped_ == Stopped::kYes) {
    feed->blocks().Stop();
  } else if (leaving_ == Leaving::kYes) {
    feed->blocks().Leave();
  }
  return feed;
}

void FrameFeeds::PostReady(std::size_t index) {
  protocol::ProductFrame product{.frame = 0, .product = 0};
  {
    const std::scoped_lock lock(mutex_);
    product = {.frame = frame_, .product = static_cast<std::uint32_t>(index)};
  }
  outbox_->Post([product](transport::Connection& connection) {
    return protocol::Send(connection, protocol::FilmReady{.product = product});
  });
}

void FrameFeeds::SendFilms() {
  base::thread::ConfigureThread("films");
  while (const std::optional<Granted> granted = AwaitGranted()) {
    SendTaken(*granted->films, granted->product);
    const std::size_t index = granted->product.product;
    bool next_due = false;
    {
      const std::scoped_lock lock(mutex_);
      PartialFilmFeed& sent = film_feeds_.at(index);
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

std::optional<FrameFeeds::Granted> FrameFeeds::AwaitGranted() {
  const std::scoped_lock lock(mutex_);
  while (stopped_ == Stopped::kNo && !FirstGranted().has_value()) {
    films_changed_.wait(mutex_);
  }
  const std::optional<std::size_t> index = FirstGranted();
  if (stopped_ == Stopped::kYes || !index.has_value()) {
    return std::nullopt;
  }
  PartialFilmFeed& feed = film_feeds_.at(*index);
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
              .product = static_cast<std::uint32_t>(*index),
          },
      .films = &*partial,
  };
}

std::optional<std::size_t> FrameFeeds::FirstGranted() const {
  const auto found = std::ranges::find_if(
      film_feeds_, [](const auto& feed) { return feed.due == Due::kGranted; });
  return found == film_feeds_.end() ? std::nullopt
                                    : std::optional(static_cast<std::size_t>(
                                          found - film_feeds_.begin()));
}

FrameFeeds::Mark FrameFeeds::MarkAt(
    std::chrono::steady_clock::time_point when) const {
  return {
      .when = when,
      .sending = sent_time_ + (sending_since_.has_value()
                                   ? when - *sending_since_
                                   : std::chrono::steady_clock::duration{}),
  };
}

void FrameFeeds::StartSending() {
  const std::scoped_lock lock(mutex_);
  sending_since_ = std::chrono::steady_clock::now();
}

void FrameFeeds::EndSending() {
  const std::scoped_lock lock(mutex_);
  if (sending_since_.has_value()) {
    sent_time_ += std::chrono::steady_clock::now() - *sending_since_;
    sending_since_.reset();
  }
}

void FrameFeeds::SendTaken(contract::pass::PartialFilms& partial,
                           protocol::ProductFrame product) {
  StartSending();
  SendMerged(partial, product);
  EndSending();
}

void FrameFeeds::SendMerged(contract::pass::PartialFilms& partial,
                            protocol::ProductFrame product) {
  const auto send = [&](const contract::film::FilmBuffers& film,
                        const contract::film::PassRanges& ranges) {
    UMBRA_LOG_DEBUG(kCluster, "film: frame {}, product {}, {} passes",
                    product.frame, product.product, ranges.passes());
    if (auto sent = outbox_->SendFilm(
            protocol::FilmSender(product, ranges, film.counts, film.vars));
        !sent.has_value()) {
      UMBRA_LOG_DEBUG(kCluster, "the film of frame {}, product {} not sent: {}",
                      product.frame, product.product, sent.error().message());
    }
  };
  static_cast<void>(partial.Take(send));
}

std::uint64_t FrameFeeds::AtHand() const {
  std::uint64_t at_hand = 0;
  for (std::size_t index = 0; index < feeds_.size(); ++index) {
    const std::uint32_t taken = feeds_.at(index)->blocks().taken();
    const std::uint32_t given = given_.at(index);
    at_hand += given > taken ? given - taken : 0;
  }
  return at_hand;
}

contract::film::PassBatch NodeFeed::Take(std::uint32_t size) {
  owner_->AskIfDue();
  const contract::film::PassBatch batch = blocks_.Take(size);
  owner_->AskIfDue();
  return batch;
}

contract::film::PassBatch NodeFeed::TakeOrIdle(std::uint32_t size,
                                               contract::pass::FeedIdle& idle) {
  // Marks the film due before the device hands it over, so the hand-over
  // finds it wanted. Marks it again once the device has handed it over:
  // see HandedOverWaiting. Then marks where the wait began, on the clock of
  // the films' sends. The part of the wait that a film spent going out
  // counts as the film wait.
  class Waiting final : public contract::pass::FeedIdle {
   public:
    Waiting(FrameFeeds& owner, std::size_t index,
            contract::pass::FeedIdle& idle)
        : owner_(&owner), index_(index), idle_(&idle) {}
    void BeforeWait() override {
      owner_->Waiting(index_);
      idle_->BeforeWait();
      owner_->HandedOverWaiting(index_);
      if (!start_.has_value()) {
        start_ = owner_->SendMark();
      }
    }

    // Where the wait began, if it began.
    [[nodiscard]] const std::optional<FrameFeeds::Mark>& start() const
        UMBRA_LIFETIMEBOUND {
      return start_;
    }

   private:
    FrameFeeds* owner_;
    std::size_t index_;
    contract::pass::FeedIdle* idle_;
    std::optional<FrameFeeds::Mark> start_;
  };
  owner_->AskIfDue();
  Waiting waiting(*owner_, index_, idle);
  const contract::film::PassBatch batch = blocks_.TakeOrIdle(size, waiting);
  if (waiting.start().has_value()) {
    owner_->WaitedSince(*waiting.start());
  }
  owner_->AskIfDue();
  return batch;
}

void NodeFeed::AfterBatch() { owner_->AfterBatch(index_); }

void NodeFeed::AfterHandOver() { owner_->ReadyIfHandedOver(index_); }

}  // namespace umbra::network::service

UMBRA_ASSUME_NONNULL_END
