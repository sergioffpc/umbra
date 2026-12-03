// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of the pass counter every device takes a render
// product's sample passes from, in batches; see
// include/umbra/device/pass_counter.h.
//
// 1. The counter holds the product's samples per pixel, at least one, and
//    hands out batches with PassCounter::Take, inline in the header.
// 2. A resumed counter whose missing passes are one range up to the end
//    starts at that range's first pass and takes batches as any counter
//    does; one whose missing passes have gaps cuts each batch from the gap
//    at its next pass with a compare-and-swap loop.
// 3. A device that finds every pass taken looks once for what follows the
//    counter, and takes from it if there is anything; ContinueWith and
//    that look each pass a sequentially consistent fence, so that a
//    device either sees what follows or took its last empty batch before
//    anything else could take a pass.
// 4. A stopped counter hands out nothing, and tells what follows it, which
//    then gives nothing either.

#include "umbra/device/pass_counter.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::device {

PassCounter::PassCounter(std::uint32_t samples_per_pixel,
                         core::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(std::max(samples_per_pixel, 1U)), progress_(progress) {}

PassCounter::PassCounter(std::uint32_t samples_per_pixel,
                         const PassRanges& held,
                         core::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(std::max(samples_per_pixel, 1U)),
      progress_(progress),
      held_(held.passes()) {
  // The complement of `held` within [0, count_), in order.
  std::uint32_t from = 0;
  for (const PassBatch& range : held.ranges()) {
    if (range.first >= count_) {
      break;
    }
    if (range.first > from) {
      missing_.push_back({.first = from, .end = range.first});
    }
    from = std::max(from, std::min(range.end, count_));
  }
  if (from < count_) {
    missing_.push_back({.first = from, .end = count_});
  }
  // Missing passes that are one range up to the end are taken from its
  // first on, as any counter takes them; none missing, from count_.
  if (missing_.empty() ||
      (missing_.size() == 1 && missing_.front().end == count_)) {
    next_.store(missing_.empty() ? count_ : missing_.front().first,
                std::memory_order_relaxed);
    missing_.clear();
  }
  if (progress_ != nullptr) {
    progress_->Add(held.passes());
  }
}

PassCounter::PassCounter(std::uint32_t samples_per_pixel, PassFeed& feed)
    : count_(std::max(samples_per_pixel, 1U)), feed_(&feed) {}

void PassCounter::Keep(std::unique_ptr<PassFeed> rest) {
  kept_rest_ = std::move(rest);
  // Release, so that a device that sees `rest` sees it whole.
  rest_.store(kept_rest_.get(), std::memory_order_release);
  // Between the store and whatever takes a pass after the call: with the
  // fence of TakeRest, either a device that took its batch before that pass
  // sees the store, or that pass is taken after the device's last Take, which
  // found every pass taken, and so is empty. Either way no pass leaves the
  // counter, to come back, for a device that will not see where it comes
  // back to.
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

void PassCounter::Stop() {
  stopped_.store(true, std::memory_order_relaxed);
  if (feed_ != nullptr) {
    feed_->OnCounterStopped();
  }
  if (PassFeed* UMBRA_NULLABLE const rest =
          rest_.load(std::memory_order_acquire);
      rest != nullptr) {
    rest->OnCounterStopped();
  }
}

PassBatch PassCounter::TakeRest(std::uint32_t size) {
  // Between the device's last Take and its look at rest_: see Keep.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  PassFeed* UMBRA_NULLABLE const rest = rest_.load(std::memory_order_acquire);
  if (rest == nullptr) {
    return {.first = count_, .end = count_};
  }
  return rest->Take(size);
}

PassBatch PassCounter::TakeMissing(std::uint32_t size) {
  std::uint64_t next = next_.load(std::memory_order_relaxed);
  while (true) {
    // The first missing range that ends after `next`.
    const auto range =
        std::ranges::upper_bound(missing_, next, {}, &PassBatch::end);
    if (range == missing_.end()) {
      // Relaxed, as Take's add: only pass numbers.
      next_.store(count_, std::memory_order_relaxed);
      return {.first = count_, .end = count_};
    }
    const std::uint64_t first = std::max<std::uint64_t>(next, range->first);
    const std::uint64_t end = std::min<std::uint64_t>(first + size, range->end);
    // On failure `next` is reloaded, and the batch cut again from there.
    if (next_.compare_exchange_weak(next, end, std::memory_order_relaxed)) {
      return {
          .first = static_cast<std::uint32_t>(first),
          .end = static_cast<std::uint32_t>(end),
      };
    }
  }
}

std::uint32_t PassCounter::taken() const {
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(next_.load(std::memory_order_relaxed), count_));
}

}  // namespace umbra::device
