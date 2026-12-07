// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the passes of its blocks to its devices;
// blocks are explained in include/umbra/remote/blocks.h.
//
// 1. BlockFeed::Take, under its lock, cuts a batch from the front of its
//    first block, dropping the block once it is empty (Next). Holding
//    nothing, it waits for Give or Stop, unless the feed has ended.
// 2. Leave, like Stop, has every Take give nothing, but keeps the blocks,
//    which Held lists, the first one cut where its devices stopped.
// 3. TakeOrIdle, about to wait for the first time, releases the lock and
//    has the device hand its film over (device::FeedIdle), then looks
//    again: a block may have come meanwhile.
// 4. With a board, a feed that holds nothing, and is not ended, looks at
//    the board before it waits: while another feed of the frame holds
//    passes, it gives none (after the device has handed its film over, as
//    before a wait), so that the device renders that product meanwhile.
//    Each change of what it holds is posted on the board, under its own
//    lock and then the board's; Nudge wakes a Take waiting, which looks
//    at the board again.

#include "umbra/remote/blocks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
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

BlockFeed::BlockFeed(FeedBoard* UMBRA_NULLABLE board, std::size_t index)
    : board_(board), index_(index) {}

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

void BlockFeed::Give(device::PassBatch block) {
  {
    const std::scoped_lock lock(mutex_);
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
  // Locked and unlocked by hand, around the wait and the idle call, so
  // that the analysis of the lock follows it; the condition variable waits
  // on the mutex itself.
  mutex_.lock();
  // The device is called before the first wait only: once it has handed
  // its film over, it holds nothing more until its next batch.
  bool idled = idle == nullptr;
  while (true) {
    const Step step = Next(size);
    if (step.then != Then::kReturn && !idled) {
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
    // kReturn's batch, or, under kMoveOn, none for now.
    mutex_.unlock();
    return step.batch;
  }
}

BlockFeed::Step BlockFeed::Next(std::uint32_t size) {
  if (state_ == State::kStopped || state_ == State::kLeaving) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (!blocks_.empty()) {
    return {.then = Then::kReturn, .batch = TakeFromFront(size)};
  }
  if (state_ == State::kLast) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (board_ != nullptr && board_->HasPassesBesides(index_)) {
    return {.then = Then::kMoveOn, .batch = {}};
  }
  return {.then = Then::kWait, .batch = {}};
}

std::uint64_t BlockFeed::taken() const {
  const std::scoped_lock lock(mutex_);
  return taken_;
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
