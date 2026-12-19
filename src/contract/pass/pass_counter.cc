// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The out-of-line members of the pass counter. Every device takes a render
// product's sample passes from it, in batches. See
// include/umbra/contract/pass/pass_counter.h.
//
// 1. The counter holds the product's samples per pixel, at least one. It
//    hands out batches with PassCounter::Take, inline in the header.
// 2. A resumed counter checks the passes its checkpoint misses:
//    a. When they are one range up to the end, the counter starts at that
//       range's first pass. It takes batches as any counter does.
//    b. When they have gaps, the counter cuts each batch from the gap at
//       its next pass, with a compare-and-swap loop.
// 3. A stopped counter hands out nothing. It tells its feed, if any, which
//    then gives nothing either.

#include "umbra/contract/pass/pass_counter.h"

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"

namespace umbra::contract::pass {

PassCounter::PassCounter(std::uint32_t samples_per_pixel,
                         base::diagnostic::ProgressPhase* UMBRA_NULLABLE
                             progress)
    : count_(std::max(samples_per_pixel, 1U)), progress_(progress) {}

PassCounter::PassCounter(
    std::uint32_t samples_per_pixel, const film::PassRanges& held,
    base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(std::max(samples_per_pixel, 1U)),
      progress_(progress),
      held_(held.passes()) {
  // The complement of `held` within [0, count_), in order.
  std::uint32_t from = 0;
  for (const film::PassBatch& range : held.ranges()) {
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
  // Missing passes that are one range up to the end are taken from the
  // range's first pass on, as any counter takes them. With none missing,
  // the counter starts at count_.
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

void PassCounter::Stop() {
  stopped_.store(true, std::memory_order_relaxed);
  if (feed_ != nullptr) {
    feed_->OnCounterStopped();
  }
}

film::PassBatch PassCounter::TakeMissing(std::uint32_t size) {
  std::uint32_t next = next_.load(std::memory_order_relaxed);
  while (true) {
    // The first missing range that ends after `next`.
    const auto range =
        std::ranges::upper_bound(missing_, next, {}, &film::PassBatch::end);
    if (range == missing_.end()) {
      // Relaxed, as Take's add: it publishes only pass numbers.
      next_.store(count_, std::memory_order_relaxed);
      return {.first = count_, .end = count_};
    }
    const std::uint32_t first = std::max(next, range->first);
    const std::uint32_t end = first + std::min(size, range->end - first);
    // On failure, the exchange reloads `next`, and the loop cuts the batch
    // again from there.
    if (next_.compare_exchange_weak(next, end, std::memory_order_relaxed)) {
      return {.first = first, .end = end};
    }
  }
}

std::uint32_t PassCounter::taken() const {
  return std::min(next_.load(std::memory_order_relaxed), count_);
}

}  // namespace umbra::contract::pass
