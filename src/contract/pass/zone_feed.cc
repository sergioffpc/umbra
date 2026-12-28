// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's feed hands the zones of its blocks to its devices.
// include/umbra/contract/pass/zone_feed.h explains blocks.
//
// 1. A device takes a zone (TakeZone). Under the feed's lock, it cuts the zone
//    from the front of the first block, and drops the block once all its image
//    tiles are taken. When the feed holds nothing and has not ended, the device
//    waits. Give, Stop, Leave and Nudge wake it, and it looks again.
// 2. Before its first wait, the device hands its film over. It lets go of the
//    lock for that. Then it looks again, since a block may have come
//    meanwhile.
// 3. The feeds of a frame may share a board. Then:
//    a. Each feed writes on the board how much work it holds, each time that
//       changes. It takes its own lock, then the board's.
//    b. A device that finds its feed empty reads the board before it waits. If
//       another feed holds work, TakeZone gives none, and the device goes on
//       to that product. It hands its film over first, as before a wait.
//    c. Nudge wakes the devices that wait, so that they read the board again.
// 4. A device that stepped aside waits in AwaitChange. It hands its film over
//    first, as before any wait. It wakes when a block comes, when the devices
//    that take change, when the feed ends, and when the last work held is
//    taken.
// 5. Stop and Leave both end the feed at once. Stop drops the blocks, and Leave
//    keeps them.

#include "umbra/contract/pass/zone_feed.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {
void FeedBoard::Set(base::quantity::ProductIndex product,
                    base::quantity::ImageTilePassTotal held) {
  const std::scoped_lock lock(mutex_);
  if (held_.size() <= product.Position()) {
    held_.resize(product.Position() + 1);
  }
  held_.at(product.Position()) = held;
}

bool FeedBoard::HasWorkBesides(base::quantity::ProductIndex product) const {
  const std::scoped_lock lock(mutex_);
  for (std::size_t other = 0; other < held_.size(); ++other) {
    if (other != product.Position() &&
        held_.at(other) > base::quantity::ImageTilePassTotal()) {
      return true;
    }
  }
  return false;
}

ZoneFeed::ZoneFeed(FeedBoard* UMBRA_NULLABLE board,
                   base::quantity::ProductIndex product)
    : board_(board), product_(product) {}

void ZoneFeed::Post() {
  if (board_ != nullptr) {
    board_->Set(product_, HandedOut());
  }
}

void ZoneFeed::Nudge() {
  // Nudge takes the lock. So a Take between its look and its wait either
  // sees the board as it is now, or is woken.
  const std::scoped_lock lock(mutex_);
  arrived_.notify_all();
}

bool ZoneFeed::IsOver() const {
  const std::scoped_lock lock(mutex_);
  return state_ == State::kStopped || state_ == State::kLeaving ||
         (state_ == State::kLast && blocks_.empty());
}

base::quantity::ImageTilePassTotal ZoneFeed::HandedOut() const {
  return state_ == State::kOpen || state_ == State::kLast
             ? work_
             : base::quantity::ImageTilePassTotal();
}

void ZoneFeed::Give(const TakenZone& block) {
  {
    const std::scoped_lock lock(mutex_);
    if (state_ == State::kOpen && block.IsEmpty()) {
      state_ = State::kLast;
    } else if (state_ == State::kOpen) {
      blocks_.push_back(block);
      work_ += block.ImageTilePasses();
    }
    changes_ += base::quantity::Count<FeedChangeTag>(1);
    Post();
  }
  arrived_.notify_all();
}

void ZoneFeed::Leave() {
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

void ZoneFeed::Stop() {
  {
    const std::scoped_lock lock(mutex_);
    state_ = State::kStopped;
    stopping_.store(true, std::memory_order_relaxed);
    blocks_.clear();
    work_ = base::quantity::ImageTilePassTotal();
    Post();
  }
  arrived_.notify_all();
}

void ZoneFeed::OnTakersChanged() {
  {
    const std::scoped_lock lock(mutex_);
    changes_ += base::quantity::Count<FeedChangeTag>(1);
  }
  arrived_.notify_all();
}

AfterRefusal ZoneFeed::AwaitChange(FeedIdle& idle) {
  // Reads the changes before the hand-over. So a block that arrives during
  // the hand-over ends the wait at once.
  mutex_.lock();
  const base::quantity::Count<FeedChangeTag> seen = changes_;
  mutex_.unlock();
  idle.BeforeWait();
  mutex_.lock();
  while (changes_ == seen &&
         HandedOut() > base::quantity::ImageTilePassTotal()) {
    arrived_.wait(mutex_);
  }
  mutex_.unlock();
  return AfterRefusal::kLookAgain;
}

TakenZone ZoneFeed::TakeZone(product::Zone /*image*/, const ZoneLimit& limit,
                             FeedIdle& idle) {
  // TakeZone locks and unlocks the mutex by hand, around the wait and the
  // idle call. So the analysis of the lock can follow it. The condition
  // variable waits on the mutex itself.
  mutex_.lock();
  // TakeZone calls the device before the first wait only. Once the device
  // hands its film over, it holds nothing more until its next zone.
  bool idled = false;
  while (true) {
    const Step step = Next(limit);
    if (step.then != Then::kReturn && !idled) {
      idled = true;
      mutex_.unlock();
      idle.BeforeWait();
      mutex_.lock();
      continue;
    }
    if (step.then == Then::kWait) {
      arrived_.wait(mutex_);
      continue;
    }
    // The zone of kReturn, or none for now under kMoveOn.
    mutex_.unlock();
    return step.zone;
  }
}

TakenZone ZoneFeed::TryTakeZone(const ZoneLimit& limit) {
  const std::scoped_lock lock(mutex_);
  if (state_ != State::kOpen && state_ != State::kLast) {
    return {};
  }
  return blocks_.empty() ? TakenZone{} : TakeZoneFromFront(limit);
}

base::quantity::ImageTilePassTotal ZoneFeed::WorkAtHand() const {
  const std::scoped_lock lock(mutex_);
  return state_ == State::kOpen || state_ == State::kLast
             ? work_
             : base::quantity::ImageTilePassTotal();
}

ZoneFeed::Step ZoneFeed::Next(const ZoneLimit& limit) {
  if (state_ == State::kStopped || state_ == State::kLeaving) {
    return {.then = Then::kReturn, .zone = {}};
  }
  if (!blocks_.empty()) {
    return {.then = Then::kReturn, .zone = TakeZoneFromFront(limit)};
  }
  if (state_ == State::kLast) {
    return {.then = Then::kReturn, .zone = {}};
  }
  if (board_ != nullptr && board_->HasWorkBesides(product_)) {
    return {.then = Then::kMoveOn, .zone = {}};
  }
  return {.then = Then::kWait, .zone = {}};
}

base::quantity::ImageTileCount ZoneFeed::taken() const {
  const std::scoped_lock lock(mutex_);
  return taken_;
}

TakenZone ZoneFeed::TakeZoneFromFront(const ZoneLimit& limit) {
  TakenZone& front = blocks_.front();
  const base::quantity::ImageTileCount image_tiles =
      limit.Of(front.zone.size(), front.passes.size());
  const TakenZone zone{
      .zone =
          {
              .first = front.zone.first,
              .end = front.zone.first + image_tiles,
          },
      .passes = front.passes,
  };
  front.zone.first = zone.zone.end;
  work_ -= zone.ImageTilePasses();
  taken_ += image_tiles;
  if (front.zone.IsEmpty()) {
    blocks_.pop_front();
  }
  Post();
  // A device that refused the work held looks again once none is left.
  if (work_ == base::quantity::ImageTilePassTotal()) {
    arrived_.notify_all();
  }
  return zone;
}

}  // namespace umbra::contract::pass
