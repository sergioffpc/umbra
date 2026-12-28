// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the passes of its blocks to its devices.
// include/umbra/contract/pass/blocks.h explains blocks.
//
// 1. A device takes a batch (Take). Under the feed's lock, it cuts the batch
//    from the front of the first block, and drops the block once it is empty.
//    When the feed holds nothing and has not ended, the device waits. Give,
//    Stop, Leave and Nudge wake it, and it looks again.
// 2. Before its first wait, the device hands its film over (TakeOrIdle). It
//    lets go of the lock for that. Then it looks again, since a block may have
//    come meanwhile.
// 3. The feeds of a frame may share a board. Then:
//    a. Each feed writes on the board how many passes it holds, each time that
//       changes. It takes its own lock, then the board's.
//    b. A device that finds its feed empty reads the board before it waits. If
//       another feed holds passes, Take gives none, and the device goes on to
//       that product. It hands its film over first, as before a wait.
//    c. Nudge wakes the devices that wait, so that they read the board again.
// 4. A device that stepped aside waits in AwaitChange. It hands its film over
//    first, as before any wait. It wakes when a block comes, when the devices
//    that take change, when the feed ends, and when the last pass held is
//    taken.
// 5. Stop and Leave both end the feed at once. Stop drops the blocks, and Leave
//    keeps them.

#include "umbra/contract/pass/blocks.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
namespace {

// The size of a batch that takes a block whole.
constexpr base::quantity::PassCount kWhole(
    std::numeric_limits<std::uint32_t>::max());

}  // namespace

void FeedBoard::Set(base::quantity::ProductIndex product,
                    base::quantity::PassTotal held) {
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
        held_.at(other) > base::quantity::PassTotal()) {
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
  return base::quantity::PassCount(
      static_cast<std::uint32_t>(std::min<std::uint64_t>(
          HandedOut().Value(), std::numeric_limits<std::uint32_t>::max())));
}

base::quantity::PassTotal BlockFeed::HandedOut() const {
  return state_ == State::kOpen || state_ == State::kLast
             ? held_
             : base::quantity::PassTotal();
}

void BlockFeed::Give(const Block& block) {
  {
    const std::scoped_lock lock(mutex_);
    if (state_ == State::kOpen && block.IsEmpty()) {
      state_ = State::kLast;
    } else if (state_ == State::kOpen) {
      blocks_.push_back(block);
      held_ += base::quantity::TotalOf(block.passes.size());
      work_ += block.ImageTilePasses();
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
    stopping_.store(true, std::memory_order_relaxed);
    Post();
  }
  arrived_.notify_all();
}

void BlockFeed::Stop() {
  {
    const std::scoped_lock lock(mutex_);
    state_ = State::kStopped;
    stopping_.store(true, std::memory_order_relaxed);
    blocks_.clear();
    held_ = base::quantity::PassTotal();
    work_ = base::quantity::ImageTilePassTotal();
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
  while (changes_ == seen && HandedOut() > base::quantity::PassTotal()) {
    arrived_.wait(mutex_);
  }
  mutex_.unlock();
  return AfterRefusal::kLookAgain;
}

film::PassBatch BlockFeed::Take(base::quantity::PassCount size) {
  return Taken({.passes = size}, nullptr).passes;
}

film::PassBatch BlockFeed::TakeOrIdle(base::quantity::PassCount size,
                                      FeedIdle& idle) {
  return Taken({.passes = size}, &idle).passes;
}

Block BlockFeed::TakeBlock(product::Zone /*image*/, const ZoneLimit& limit,
                           FeedIdle& idle) {
  return Taken({.passes = kWhole, .zone = &limit}, &idle);
}

Block BlockFeed::TryTakeBlock(const ZoneLimit& limit) {
  const std::scoped_lock lock(mutex_);
  if (state_ != State::kOpen && state_ != State::kLast) {
    return {};
  }
  return blocks_.empty() ? Block{} : TakeZoneFromFront(limit);
}

base::quantity::ImageTilePassTotal BlockFeed::WorkAtHand() const {
  const std::scoped_lock lock(mutex_);
  return state_ == State::kOpen || state_ == State::kLast
             ? work_
             : base::quantity::ImageTilePassTotal();
}

Block BlockFeed::Taken(Cut cut, FeedIdle* UMBRA_NULLABLE idle) {
  // Taken locks and unlocks the mutex by hand, around the wait and the idle
  // call. So the analysis of the lock can follow it. The condition variable
  // waits on the mutex itself.
  mutex_.lock();
  // Taken calls the device before the first wait only. Once the device
  // hands its film over, it holds nothing more until its next batch.
  bool idled = idle == nullptr;
  while (true) {
    const Step step = Next(cut);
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

BlockFeed::Step BlockFeed::Next(Cut cut) {
  if (state_ == State::kStopped || state_ == State::kLeaving) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (!blocks_.empty()) {
    return {
        .then = Then::kReturn,
        .batch = cut.zone != nullptr ? TakeZoneFromFront(*cut.zone)
                                     : TakeFromFront(cut.passes),
    };
  }
  if (state_ == State::kLast) {
    return {.then = Then::kReturn, .batch = {}};
  }
  if (board_ != nullptr && board_->HasPassesBesides(product_)) {
    return {.then = Then::kMoveOn, .batch = {}};
  }
  return {.then = Then::kWait, .batch = {}};
}

base::quantity::PassTotal BlockFeed::taken() const {
  const std::scoped_lock lock(mutex_);
  return taken_;
}

Block BlockFeed::TakeFromFront(base::quantity::PassCount size) {
  Block& front = blocks_.front();
  const base::quantity::PassCount passes = std::min(
      std::max(size, base::quantity::PassCount(1)), front.passes.size());
  const Block batch{
      .zone = front.zone,
      .passes =
          {
              .first = front.passes.first,
              .end = front.passes.first + passes,
          },
  };
  front.passes.first += passes;
  work_ -= batch.ImageTilePasses();
  if (front.passes.IsEmpty()) {
    blocks_.pop_front();
  }
  held_ -= base::quantity::TotalOf(passes);
  taken_ += base::quantity::TotalOf(passes);
  Post();
  // A device that refused the passes held looks again once none is left.
  if (held_ == base::quantity::PassTotal()) {
    arrived_.notify_all();
  }
  return batch;
}

Block BlockFeed::TakeZoneFromFront(const ZoneLimit& limit) {
  Block& front = blocks_.front();
  const base::quantity::ImageTileCount image_tiles =
      limit.Of(front.zone.size(), front.passes.size());
  const Block zone{
      .zone =
          {
              .first = front.zone.first,
              .end = front.zone.first + image_tiles,
          },
      .passes = front.passes,
  };
  front.zone.first = zone.zone.end;
  work_ -= zone.ImageTilePasses();
  if (front.zone.IsEmpty()) {
    UsedUp();
  }
  Post();
  return zone;
}

void BlockFeed::UsedUp() {
  const base::quantity::PassCount passes = blocks_.front().passes.size();
  blocks_.pop_front();
  held_ -= base::quantity::TotalOf(passes);
  taken_ += base::quantity::TotalOf(passes);
  // A device that refused the passes held looks again once none is left.
  if (held_ == base::quantity::PassTotal()) {
    arrived_.notify_all();
  }
}

}  // namespace umbra::contract::pass
