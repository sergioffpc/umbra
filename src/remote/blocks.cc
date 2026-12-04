// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the passes of its blocks to its devices;
// blocks are explained in include/umbra/remote/blocks.h.
//
// 1. BlockFeed::Take, under its lock, cuts a batch from the front of its
//    first block, dropping the block once it is empty (Next). Holding
//    nothing, it waits for Give or Stop, unless the feed has ended.
// 2. After it cuts a batch, and before it waits, it decides whether to ask
//    for the next block (Due): it asks when it is open, awaits no answer,
//    and holds fewer passes than the block it last asked for. From its
//    third request on, it sizes the block from the passes taken since the
//    last request over the time since then. It sends the request after the
//    lock is released, so that the send never holds up another device,
//    then, with no batch to return, takes the lock again and waits.
// 3. Holding nothing while its request awaits its block, it sends the
//    request once more (Repeat), with the passes taken so far, before it
//    waits: the coordinator holds a request it cannot answer until no pass
//    can come back, and learns from this one that the feed holds none.
// 4. Leave, like Stop, has every Take give nothing, but keeps the blocks,
//    which Held lists, the first one cut where its devices stopped.
// 5. TakeOrIdle, about to wait for the first time, releases the lock and
//    has the device hand its film over (device::FeedIdle), then looks
//    again: a block may have come meanwhile.
// 6. With a board, a feed that holds nothing, and is not ended, looks at
//    the board before it waits: while another feed of the frame holds
//    passes, it gives none (after the device has handed its film over, as
//    before a wait), so that the device renders that product meanwhile.
//    Each change of what it holds is posted on the board, under its own
//    lock and then the board's; Nudge wakes a Take waiting, which looks
//    at the board again.

#include "umbra/remote/blocks.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_counter.h"

namespace umbra::remote {

void FeedBoard::Set(std::size_t index, std::uint64_t held) {
  const std::scoped_lock lock(mutex_);
  if (held_.size() <= index) {
    held_.resize(index + 1, 0);
  }
  held_.at(index) = held;
}

bool FeedBoard::HasPassesBesides(std::size_t index) const {
  const std::scoped_lock lock(mutex_);
  for (std::size_t other = 0; other < held_.size(); ++other) {
    if (other != index && held_.at(other) > 0) {
      return true;
    }
  }
  return false;
}

BlockFeed::BlockFeed(std::uint32_t first_wanted, BlockRequester request,
                     FeedBoard* UMBRA_NULLABLE board, std::size_t index)
    : request_(std::move(request)),
      board_(board),
      index_(index),
      wanted_(std::max(first_wanted, 1U)) {}

void BlockFeed::Post() {
  if (board_ != nullptr) {
    board_->Set(index_,
                state_ == State::kOpen || state_ == State::kLast ? held_ : 0);
  }
}

void BlockFeed::Nudge() {
  // Under the lock, so that a Take between its look and its wait sees the
  // board as it is now, or is woken.
  const std::scoped_lock lock(mutex_);
  arrived_.notify_all();
}

bool BlockFeed::IsOver() const {
  const std::scoped_lock lock(mutex_);
  return state_ == State::kStopped || state_ == State::kLeaving ||
         (state_ == State::kLast && blocks_.empty());
}

bool BlockFeed::HasAtHand() const {
  const std::scoped_lock lock(mutex_);
  return (state_ == State::kOpen || state_ == State::kLast) && held_ > 0;
}

void BlockFeed::Start() {
  std::optional<Ask> ask;
  {
    const std::scoped_lock lock(mutex_);
    ask = Due();
  }
  if (ask.has_value()) {
    request_(ask->wanted, ask->taken);
  }
}

void BlockFeed::Give(device::PassBatch block) {
  {
    const std::scoped_lock lock(mutex_);
    asking_ = Asking::kNo;
    if (state_ == State::kOpen && block.IsEmpty()) {
      state_ = State::kLast;
    } else if (state_ == State::kOpen) {
      blocks_.push_back(block);
      held_ += block.size();
    }
    Post();
  }
  arrived_.notify_all();
}

void BlockFeed::Leave() {
  {
    const std::scoped_lock lock(mutex_);
    if (state_ != State::kStopped) {
      state_ = State::kLeaving;
    }
    Post();
  }
  arrived_.notify_all();
}

std::vector<device::PassBatch> BlockFeed::Held() const {
  const std::scoped_lock lock(mutex_);
  return {blocks_.begin(), blocks_.end()};
}

void BlockFeed::Stop() {
  {
    const std::scoped_lock lock(mutex_);
    state_ = State::kStopped;
    blocks_.clear();
    held_ = 0;
    Post();
  }
  arrived_.notify_all();
}

device::PassBatch BlockFeed::Take(std::uint32_t size) {
  return Taken(size, nullptr);
}

device::PassBatch BlockFeed::TakeOrIdle(std::uint32_t size,
                                        device::FeedIdle& idle) {
  return Taken(size, &idle);
}

device::PassBatch BlockFeed::Taken(std::uint32_t size,
                                   device::FeedIdle* UMBRA_NULLABLE idle) {
  // Locked and unlocked by hand, around the wait, the idle call and the
  // request, so that the analysis of the lock follows it; the condition
  // variable waits on the mutex itself.
  mutex_.lock();
  // The device is called before the first wait only: once it has handed
  // its film over, it holds nothing more until its next batch.
  bool idled = idle == nullptr;
  while (true) {
    const Step step = Next(size);
    const bool waits = step.then == Then::kWait || step.then == Then::kMoveOn;
    if (waits && !idled) {
      idled = true;
      mutex_.unlock();
      idle->BeforeWait();
      mutex_.lock();
      continue;
    }
    if (step.then == Then::kWait) {
      arrived_.wait(mutex_);
      continue;
    }
    if (step.then == Then::kMoveOn) {
      mutex_.unlock();
      return {};
    }
    mutex_.unlock();
    if (step.ask.has_value()) {
      request_(step.ask->wanted, step.ask->taken);
    }
    if (step.then == Then::kReturn) {
      return step.batch;
    }
    mutex_.lock();
  }
}

BlockFeed::Step BlockFeed::Next(std::uint32_t size) {
  if (state_ == State::kStopped || state_ == State::kLeaving) {
    return {.then = Then::kReturn, .batch = {}, .ask = std::nullopt};
  }
  if (!blocks_.empty()) {
    const device::PassBatch batch = TakeFromFront(size);
    return {.then = Then::kReturn, .batch = batch, .ask = Due()};
  }
  if (state_ == State::kLast) {
    return {.then = Then::kReturn, .batch = {}, .ask = std::nullopt};
  }
  if (board_ != nullptr && board_->HasPassesBesides(index_)) {
    return {.then = Then::kMoveOn, .batch = {}, .ask = std::nullopt};
  }
  std::optional<Ask> ask = Due();
  if (!ask.has_value()) {
    ask = Repeat();
  }
  if (ask.has_value()) {
    return {.then = Then::kAskAgain, .batch = {}, .ask = ask};
  }
  return {.then = Then::kWait, .batch = {}, .ask = std::nullopt};
}

std::optional<BlockFeed::Ask> BlockFeed::Repeat() {
  if (state_ != State::kOpen || asking_ != Asking::kAwaiting || held_ > 0) {
    return std::nullopt;
  }
  asking_ = Asking::kRepeated;
  return Ask{.wanted = wanted_, .taken = taken_};
}

std::uint64_t BlockFeed::taken() const {
  const std::scoped_lock lock(mutex_);
  return taken_;
}

std::uint32_t BlockFeed::wanted() const {
  const std::scoped_lock lock(mutex_);
  return wanted_;
}

std::optional<BlockFeed::Ask> BlockFeed::Due() {
  if (state_ != State::kOpen || asking_ != Asking::kNo || held_ >= wanted_) {
    return std::nullopt;
  }
  const auto now = std::chrono::steady_clock::now();
  // The first interval holds every device's first batch, taken at once:
  // the rate is measured from the second request on.
  constexpr std::uint32_t kUnmeasuredRequests = 2;
  if (requests_ >= kUnmeasuredRequests) {
    const std::chrono::duration<double> since = now - last_request_;
    const auto passes = static_cast<double>(taken_ - taken_at_last_request_);
    if (since.count() > 0.0 && passes > 0.0) {
      const double block = passes / since.count() *
                           std::chrono::duration<double>(kBlockTime).count();
      wanted_ = static_cast<std::uint32_t>(std::clamp(
          block, 1.0,
          static_cast<double>(std::numeric_limits<std::uint32_t>::max())));
    }
  }
  ++requests_;
  last_request_ = now;
  taken_at_last_request_ = taken_;
  asking_ = Asking::kAwaiting;
  return Ask{.wanted = wanted_, .taken = taken_};
}

device::PassBatch BlockFeed::TakeFromFront(std::uint32_t size) {
  device::PassBatch& front = blocks_.front();
  const std::uint32_t passes = std::min(std::max(size, 1U), front.size());
  const device::PassBatch batch{
      .first = front.first,
      .end = front.first + passes,
  };
  front.first += passes;
  if (front.IsEmpty()) {
    blocks_.pop_front();
  }
  held_ -= passes;
  taken_ += passes;
  Post();
  return batch;
}

}  // namespace umbra::remote
