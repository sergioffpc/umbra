// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The returned ranges of a coordinator's product; what they are and why is
// in include/umbra/remote/returned_passes.h.
//
// 1. Every member takes the lock. A block is cut from the last returned
//    range when there is one, else taken from the counter, and its passes
//    are added to those held; counting passes as rendered, or returning
//    them, takes them off, and taking off more than are held is a fault
//    that ends the process, since a pass would then render twice or never.
// 2. A device that found the counter exhausted cuts its batch from a
//    returned range, waiting on the lock's condition variable while there
//    is none and passes are held; Return, Count and ForgetHeld wake it.
//    Once it has its batch, or none, it releases the lock and wakes the
//    coordinator's wait under that wait's own lock, which the coordinator
//    may hold while it calls in here: taken in the other order, the two
//    locks could deadlock.
// 3. A stopped counter gives no block, wakes the devices waiting for a
//    returned range, which then take nothing, and counts as spent, so the
//    coordinator's wait ends with the blocks its workers hold.

#include "umbra/remote/returned_passes.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string_view>

#include "umbra/core/log.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"

namespace umbra::remote {

ReturnedPasses::ReturnedPasses(device::PassCounter& passes,
                               std::mutex& woken_mutex,
                               std::condition_variable_any& woken)
    : passes_(&passes), woken_mutex_(&woken_mutex), woken_(&woken) {}

device::PassBatch ReturnedPasses::TakeBlock(std::uint32_t size) {
  const std::scoped_lock lock(mutex_);
  if (passes_->IsStopped()) {
    const std::uint32_t end = passes_->count();
    return {.first = end, .end = end};
  }
  const device::PassBatch block =
      returned_.empty() ? passes_->Take(std::max(size, 1U)) : CutReturned(size);
  held_ += block.size();
  return block;
}

void ReturnedPasses::Return(device::PassBatch range) {
  if (range.IsEmpty()) {
    return;
  }
  {
    const std::scoped_lock lock(mutex_);
    Release(range.size(), "returned");
    returned_.push_back(range);
  }
  changed_.notify_all();
}

std::uint64_t ReturnedPasses::Recall(device::PassBatch range) {
  {
    const std::scoped_lock lock(mutex_);
    if (range.IsEmpty() || IsSpentLocked()) {
      return 0;
    }
    returned_.push_back(range);
  }
  changed_.notify_all();
  return range.size();
}

void ReturnedPasses::Count(std::uint64_t passes) {
  passes_->Count(passes);
  {
    const std::scoped_lock lock(mutex_);
    Release(passes, "counted");
  }
  changed_.notify_all();
}

bool ReturnedPasses::IsSpent() const {
  const std::scoped_lock lock(mutex_);
  return IsSpentLocked();
}

bool ReturnedPasses::IsSpentLocked() const {
  return passes_->IsStopped() || (returned_.empty() && held_ == 0 &&
                                  passes_->taken() == passes_->count());
}

bool ReturnedPasses::HasPassAtHand() const {
  const std::scoped_lock lock(mutex_);
  return !passes_->IsStopped() &&
         (!returned_.empty() || passes_->taken() < passes_->count());
}

void ReturnedPasses::ForgetHeld() {
  {
    const std::scoped_lock lock(mutex_);
    held_ = 0;
  }
  changed_.notify_all();
}

device::PassBatch ReturnedPasses::Take(std::uint32_t size) {
  // Locked and unlocked by hand, around the wait, so that the analysis of
  // the lock follows it; the condition variable waits on the mutex itself.
  mutex_.lock();
  while (returned_.empty() && held_ > 0 && !passes_->IsStopped()) {
    changed_.wait(mutex_);
  }
  const std::uint32_t end = passes_->count();
  const device::PassBatch batch = returned_.empty() || passes_->IsStopped()
                                      ? device::PassBatch{.first = end,
                                                          .end = end,}
                                      : CutReturned(size);
  mutex_.unlock();
  // After the unlock: the coordinator calls in here under the lock of its
  // wait, which a wake made under mutex_ would take in the opposite order.
  {
    const std::scoped_lock lock(*woken_mutex_);
    woken_->notify_all();
  }
  return batch;
}

void ReturnedPasses::OnCounterStopped() {
  {
    // Under the lock, so that a wait cannot miss the stop between its look
    // at the counter and its sleep.
    const std::scoped_lock lock(mutex_);
  }
  changed_.notify_all();
  // After mutex_, as Take does, for the same order of the two locks.
  const std::scoped_lock lock(*woken_mutex_);
  woken_->notify_all();
}

void ReturnedPasses::Release(std::uint64_t passes, std::string_view what) {
  if (passes > held_) {
    core::Log(core::LogLevel::kFatal, core::LogComponent::kCluster,
              std::format("the returned passes: {} passes {}, but only {} "
                          "held",
                          passes, what, held_));
    std::abort();
  }
  held_ -= passes;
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
