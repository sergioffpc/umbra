// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the passes of its blocks to its devices.
// include/umbra/remote/blocks.h explains blocks.
//
// 1. BlockFeed::Take cuts a batch from the front of the first block, under
//    the feed's lock. TakeFromFront drops the block once it is empty.
//    When the feed holds nothing and has not ended, Take waits to be woken:
//    by Give, Stop, Leave or Nudge.
// 2. Leave, like Stop, has every Take give nothing. Leave keeps the blocks,
//    though. The first block is cut where the devices stopped.
// 3. TakeOrIdle is about to wait for the first time. It releases the lock
//    and has the device hand its film over (device::FeedIdle). Then it
//    looks again, since a block may have come meanwhile.
// 4. With a board, a feed that holds nothing and has not ended looks at the
//    board before it waits:
//    a. While another feed of the frame holds passes, Take gives none. The
//       device then renders that product meanwhile. The device first hands
//       its film over, as before a wait.
//    b. The feed posts each change of what it holds on the board. It takes
//       its own lock, then the board's.
//    c. Nudge wakes a waiting Take, which looks at the board again.

#include "umbra/remote/blocks.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/pass_counter.h"

namespace umbra::remote {

void FeedBoard::Set(std::size_t index, std::uint32_t held) {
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
    board_->Set(index_, HandedOut());
  }
}

void BlockFeed::Nudge() {
  // Nudge takes the lock. So a Take between its look and its wait either
  // sees the board as it is now, or is woken.
  const std::scoped_lock lock(mutex_);
  arrived_.notify_all();
}

bool BlockFeed::IsOver() const {
  const std::scoped_lock lock(mutex_);
  return state_ == State::kStopped || state_ == State::kLeaving ||
         (state_ == State::kLast && blocks_.empty());
}

std::uint32_t BlockFeed::AtHand() const {
  const std::scoped_lock lock(mutex_);
  return HandedOut();
}

std::uint32_t BlockFeed::HandedOut() const {
  return state_ == State::kOpen || state_ == State::kLast ? held_ : 0;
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
  // Taken locks and unlocks the mutex by hand, around the wait and the idle
  // call. So the analysis of the lock can follow it. The condition variable
  // waits on the mutex itself.
  mutex_.lock();
  // Taken calls the device before the first wait only. Once the device
  // hands its film over, it holds nothing more until its next batch.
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
    // The batch of kReturn, or none for now under kMoveOn.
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

std::uint32_t BlockFeed::taken() const {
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
