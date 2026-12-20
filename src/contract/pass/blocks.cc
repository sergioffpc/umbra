// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the passes of its blocks to its devices.
// include/umbra/contract/pass/blocks.h explains blocks.
//
// 1. BlockFeed::Take cuts a batch from the front of the first block, under
//    the feed's lock. TakeFromFront drops the block once it is empty.
//    When the feed holds nothing and has not ended, Take waits to be woken:
//    by Give, Stop, Leave or Nudge.
// 2. Leave, like Stop, has every Take give nothing. Leave keeps the blocks,
//    though. The first block is cut where the devices stopped.
// 3. TakeOrIdle is about to wait for the first time. It releases the lock
//    and has the device hand its film over (FeedIdle). Then it
//    looks again, since a block may have come meanwhile.
// 4. With a board, a feed that holds nothing and has not ended looks at the
//    board before it waits:
//    a. While another feed of the frame holds passes, Take gives none. The
//       device then renders that product meanwhile. The device first hands
//       its film over, as before a wait.
//    b. The feed posts each change of what it holds on the board. It takes
//       its own lock, then the board's.
//    c. Nudge wakes a waiting Take, which looks at the board again.
// 5. A device that refuses the passes at hand waits in AwaitChange. It
//    hands its film over first, as before any wait. Give, OnTakersChanged,
//    the end of the feed, and the take of the last pass held wake it.

#include "umbra/contract/pass/blocks.h"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/pass_feed.h"

namespace umbra::contract::pass {

void FeedBoard::Set(base::quantity::ProductIndex product,
                    base::quantity::PassCount held) {
  const std::scoped_lock lock(mutex_);
  if (held_.size() <= product.Position()) {
    held_.resize(product.Position() + 1);
  }
  held_.at(product.Position()) = held;
}

bool FeedBoard::HasPassesBesides(base::quantity::ProductIndex product) const {
  const std::scoped_lock lock(mutex_);
  for (std::size_t other = 0; other < held_.size(); ++other) {
    if (other != product.Position() &&
        held_.at(other) > base::quantity::PassCount()) {
      return true;
    }
  }
  return false;
}

BlockFeed::BlockFeed(FeedBoard* UMBRA_NULLABLE board,
                     base::quantity::ProductIndex product)
    : board_(board), product_(product) {}

void BlockFeed::Post() {
  if (board_ != nullptr) {
    board_->Set(product_, HandedOut());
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

base::quantity::PassCount BlockFeed::AtHand() const {
  const std::scoped_lock lock(mutex_);
  return HandedOut();
}

base::quantity::PassCount BlockFeed::HandedOut() const {
  return state_ == State::kOpen || state_ == State::kLast
             ? held_
             : base::quantity::PassCount();
}

void BlockFeed::Give(film::PassBatch block) {
  {
    const std::scoped_lock lock(mutex_);
    if (state_ == State::kOpen && block.IsEmpty()) {
      state_ = State::kLast;
    } else if (state_ == State::kOpen) {
      blocks_.push_back(block);
      held_ += block.size();
    }
    changes_ += base::quantity::Count<FeedChangeTag>(1);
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
    held_ = base::quantity::PassCount();
    Post();
  }
  arrived_.notify_all();
}

void BlockFeed::OnTakersChanged() {
  {
    const std::scoped_lock lock(mutex_);
    changes_ += base::quantity::Count<FeedChangeTag>(1);
  }
  arrived_.notify_all();
}

AfterRefusal BlockFeed::AwaitChange(FeedIdle& idle) {
  // Reads the changes before the hand-over. So a block that arrives during
  // the hand-over ends the wait at once.
  mutex_.lock();
  const base::quantity::Count<FeedChangeTag> seen = changes_;
  mutex_.unlock();
  idle.BeforeWait();
  mutex_.lock();
  while (changes_ == seen && HandedOut() > base::quantity::PassCount()) {
    arrived_.wait(mutex_);
  }
  mutex_.unlock();
  return AfterRefusal::kLookAgain;
}

film::PassBatch BlockFeed::Take(base::quantity::PassCount size) {
  return Taken(size, nullptr);
}

film::PassBatch BlockFeed::TakeOrIdle(base::quantity::PassCount size,
                                      FeedIdle& idle) {
  return Taken(size, &idle);
}

film::PassBatch BlockFeed::Taken(base::quantity::PassCount size,
                                 FeedIdle* UMBRA_NULLABLE idle) {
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

BlockFeed::Step BlockFeed::Next(base::quantity::PassCount size) {
  if (state_ == State::kStopped || state_ == State::kLeaving) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (!blocks_.empty()) {
    return {.then = Then::kReturn, .batch = TakeFromFront(size)};
  }
  if (state_ == State::kLast) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (board_ != nullptr && board_->HasPassesBesides(product_)) {
    return {.then = Then::kMoveOn, .batch = {}};
  }
  return {.then = Then::kWait, .batch = {}};
}

base::quantity::PassCount BlockFeed::taken() const {
  const std::scoped_lock lock(mutex_);
  return taken_;
}

film::PassBatch BlockFeed::TakeFromFront(base::quantity::PassCount size) {
  film::PassBatch& front = blocks_.front();
  const base::quantity::PassCount passes =
      std::min(std::max(size, base::quantity::PassCount(1)), front.size());
  const film::PassBatch batch{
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
  // A device that refused the passes held looks again once none is left.
  if (held_ == base::quantity::PassCount()) {
    arrived_.notify_all();
  }
  return batch;
}

}  // namespace umbra::contract::pass
