// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The returned ranges of a coordinator's product; what they are and why is
// in include/umbra/remote/returned_passes.h.
//
// 1. Every member takes the lock. A block is cut from the last returned
//    range when there is one, else taken from the counter, and its passes
//    are added to those held not reported taken. Counting passes reported
//    taken moves them to those held counted, and uncounting moves them
//    back; returning passes takes them off the first count, releasing the
//    passes of a film off the second. Taking off more than a count has is
//    a fault that ends the process, since a pass would then render twice
//    or never.
// 2. A device that found the counter exhausted cuts its batch from a
//    returned range, or takes none when there is none, without waiting for
//    the passes held: it leaves the product, and comes back for those
//    returned later (docs/adr/0027-devices-run-one-frame-ahead.md). Once it
//    has its batch, or none, it releases the lock and wakes the
//    coordinator's wait under that wait's own lock, which the coordinator
//    may hold while it calls in here: taken in the other order, the two
//    locks could deadlock.
// 3. A stopped counter gives no block, no batch, and counts as spent, so
//    the coordinator's wait ends with the blocks its workers hold.

#include "umbra/remote/returned_passes.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string_view>

#include "umbra/core/bell.h"
#include "umbra/core/log.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_counter.h"

namespace umbra::remote {

ReturnedPasses::ReturnedPasses(device::PassCounter& passes,
                               std::mutex& woken_mutex,
                               std::condition_variable_any& woken,
                               core::Bell& returns)
    : passes_(&passes),
      woken_mutex_(&woken_mutex),
      woken_(&woken),
      returns_(&returns) {}

device::PassBatch ReturnedPasses::TakeBlock(std::uint32_t size) {
  const std::scoped_lock lock(mutex_);
  if (passes_->IsStopped()) {
    const std::uint32_t end = passes_->count();
    return {.first = end, .end = end};
  }
  const device::PassBatch block =
      returned_.empty() ? passes_->Take(std::max(size, 1U)) : CutReturned(size);
  unreported_ += block.size();
  return block;
}

void ReturnedPasses::Return(device::PassBatch range) {
  if (range.IsEmpty()) {
    return;
  }
  {
    const std::scoped_lock lock(mutex_);
    TakeOff(unreported_, range.size(), "returned");
    returned_.push_back(range);
  }
  // Once the range can be taken: a device that comes back on the ring
  // finds it.
  returns_->Ring();
}

void ReturnedPasses::Count(std::uint64_t passes) {
  passes_->Count(passes);
  const std::scoped_lock lock(mutex_);
  TakeOff(unreported_, passes, "counted");
  reported_ += passes;
}

void ReturnedPasses::Uncount(std::uint64_t passes) {
  passes_->Uncount(passes);
  const std::scoped_lock lock(mutex_);
  TakeOff(reported_, passes, "uncounted");
  unreported_ += passes;
}

void ReturnedPasses::Release(std::uint64_t passes) {
  const std::scoped_lock lock(mutex_);
  TakeOff(reported_, passes, "released");
}

bool ReturnedPasses::IsSpent() const {
  const std::scoped_lock lock(mutex_);
  return passes_->IsStopped() ||
         (IsExhausted() && unreported_ == 0 && reported_ == 0);
}

bool ReturnedPasses::IsAllReported() const {
  const std::scoped_lock lock(mutex_);
  return passes_->IsStopped() || (IsExhausted() && unreported_ == 0);
}

bool ReturnedPasses::IsExhausted() const {
  return returned_.empty() && passes_->taken() == passes_->count();
}

bool ReturnedPasses::HasReturned() const {
  const std::scoped_lock lock(mutex_);
  return !passes_->IsStopped() && !returned_.empty();
}

bool ReturnedPasses::HasPassAtHand() const {
  const std::scoped_lock lock(mutex_);
  return !passes_->IsStopped() &&
         (!returned_.empty() || passes_->taken() < passes_->count());
}

void ReturnedPasses::ForgetHeld() {
  const std::scoped_lock lock(mutex_);
  unreported_ = 0;
  reported_ = 0;
}

device::PassBatch ReturnedPasses::Take(std::uint32_t size) {
  device::PassBatch batch{.first = 0, .end = 0};
  {
    const std::scoped_lock lock(mutex_);
    const std::uint32_t end = passes_->count();
    batch = returned_.empty() || passes_->IsStopped()
                ? device::PassBatch{.first = end, .end = end}
                : CutReturned(size);
  }
  // After the unlock: the coordinator calls in here under the lock of its
  // wait, which a wake made under mutex_ would take in the opposite order.
  {
    const std::scoped_lock lock(*woken_mutex_);
    woken_->notify_all();
  }
  return batch;
}

void ReturnedPasses::OnCounterStopped() {
  // Under the wait's own lock, so that the coordinator's wait cannot miss
  // the stop between its look at the counter and its sleep.
  const std::scoped_lock lock(*woken_mutex_);
  woken_->notify_all();
}

void ReturnedPasses::TakeOff(std::uint64_t& count, std::uint64_t passes,
                             std::string_view what) {
  if (passes > count) {
    core::Log(core::LogLevel::kFatal, core::LogComponent::kCluster,
              std::format("the returned passes: {} passes {}, but only {} "
                          "held",
                          passes, what, count));
    std::abort();
  }
  count -= passes;
}

device::PassBatch ReturnedPasses::CutReturned(std::uint32_t size) {
  device::PassBatch& range = returned_.back();
  const std::uint32_t passes = std::min(std::max(size, 1U), range.size());
  const device::PassBatch batch{
      .first = range.first,
      .end = range.first + passes,
  };
  range.first += passes;
  if (range.IsEmpty()) {
    returned_.pop_back();
  }
  return batch;
}

}  // namespace umbra::remote
