// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The parts of the pass counter that run rarely: how a counter is made, how it
// is stopped, and how it hands out passes with gaps.
// include/umbra/contract/pass/pass_counter.h says what the counter is, and
// holds the parts that run for every batch.
//
// 1. A counter made from a checkpoint first lists the passes that the
//    checkpoint lacks, as ranges:
//    a. When they are one range that goes up to the last pass, the counter
//       starts at the range's first pass. It then takes batches as any counter
//       does.
//    b. When there are gaps, the counter keeps the list. Each batch comes from
//       the first range that is not used up. A compare-and-swap loop takes it:
//       when another device has moved the counter meanwhile, the loop cuts the
//       batch again from there.
// 2. A stopped counter hands out nothing. It tells its feed, if any, which then
//    gives nothing either.

#include "umbra/contract/pass/pass_counter.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/image_tiles.h"

namespace umbra::contract::pass {

namespace {

// The passes of a product of `samples_per_pixel`, at least 1.
base::quantity::PassCount PassesToCount(
    base::quantity::SampleCount samples_per_pixel) {
  return std::max(base::quantity::PassesOf(samples_per_pixel),
                  base::quantity::PassCount(1));
}

}  // namespace

PassCounter::PassCounter(base::quantity::SampleCount samples_per_pixel,
                         base::diagnostic::ProgressPhase* UMBRA_NULLABLE
                             progress)
    : count_(PassesToCount(samples_per_pixel)), progress_(progress) {}

PassCounter::PassCounter(
    base::quantity::SampleCount samples_per_pixel, const film::PassRanges& held,
    base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(PassesToCount(samples_per_pixel)),
      held_(held.passes()),
      progress_(progress) {
  // The pass after the product's last.
  const base::quantity::PassIndex end = base::quantity::PassIndex() + count_;
  // The complement of `held` within [0, end), in order.
  base::quantity::PassIndex from;
  for (const film::PassBatch& range : held.ranges()) {
    if (range.first >= end) {
      break;
    }
    if (range.first > from) {
      missing_.push_back({.first = from, .end = range.first});
    }
    from = std::max(from, std::min(range.end, end));
  }
  if (from < end) {
    missing_.push_back({.first = from, .end = end});
  }
  // Missing passes that are one range up to the end are taken from the
  // range's first pass on, as any counter takes them. With none missing,
  // the counter starts at the end.
  if (missing_.empty() ||
      (missing_.size() == 1 && missing_.front().end == end)) {
    next_.store((missing_.empty() ? end : missing_.front().first).Value(),
                std::memory_order_relaxed);
    first_ = base::quantity::PassIndex(next_.load(std::memory_order_relaxed));
    missing_.clear();
  }
  if (progress_ != nullptr) {
    progress_->Add(held.passes().Value());
  }
}

PassCounter::PassCounter(base::quantity::SampleCount samples_per_pixel,
                         PassFeed& feed)
    : count_(PassesToCount(samples_per_pixel)), feed_(&feed) {}

void PassCounter::Stop() {
  stopped_.store(true, std::memory_order_relaxed);
  if (feed_ != nullptr) {
    feed_->OnCounterStopped();
  }
}

film::PassBatch PassCounter::TakeMissing(base::quantity::PassCount size) {
  std::uint32_t next = next_.load(std::memory_order_relaxed);
  while (true) {
    // The first missing range that ends after `next`.
    const auto range = std::ranges::upper_bound(
        missing_, base::quantity::PassIndex(next), {}, &film::PassBatch::end);
    if (range == missing_.end()) {
      // Relaxed, as Take's add: it publishes only pass numbers.
      next_.store(count_.Value(), std::memory_order_relaxed);
      return None();
    }
    // The batch is cut on raw pass numbers, as the atomic holds them.
    const std::uint32_t first = std::max(next, range->first.Value());
    const std::uint32_t end =
        first + std::min(size.Value(), range->end.Value() - first);
    // On failure, the exchange reloads `next`, and the loop cuts the batch
    // again from there.
    if (next_.compare_exchange_weak(next, end, std::memory_order_relaxed)) {
      return {
          .first = base::quantity::PassIndex(first),
          .end = base::quantity::PassIndex(end),
      };
    }
  }
}

Block PassCounter::TakeBlock(product::Zone image,
                             base::quantity::ImageTileCount size,
                             FeedIdle& idle) {
  if (IsStopped()) {
    return {};
  }
  if (feed_ != nullptr) {
    return feed_->TakeBlock(image, idle);
  }
  return TryTakeBlock(image, size);
}

Block PassCounter::TryTakeBlock(product::Zone image,
                                base::quantity::ImageTileCount size) {
  if (IsStopped()) {
    return {};
  }
  if (feed_ != nullptr) {
    return feed_->TryTakeBlock();
  }
  const film::PassBatch all{
      .first = first_,
      .end = base::quantity::PassIndex() + count_,
  };
  const std::span<const film::PassBatch> ranges =
      missing_.empty() ? std::span(&all, 1) : std::span(missing_);
  const std::uint32_t block =
      next_block_.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t zone = block / ranges.size();
  const std::uint64_t first = image.first.Value() + (zone * size.Value());
  if (first >= image.end.Value()) {
    // Every block is handed out: every pass is taken.
    next_.store(count_.Value(), std::memory_order_relaxed);
    return {};
  }
  return {
      .zone =
          {
              .first = base::quantity::ImageTileIndex(
                  static_cast<std::uint32_t>(first)),
              .end = std::min(base::quantity::ImageTileIndex(
                                  static_cast<std::uint32_t>(first)) +
                                  size,
                              image.end),
          },
      .passes = ranges.subspan(block % ranges.size()).front(),
  };
}

void PassCounter::Rendered(const Block& step,
                           base::quantity::ImageTileCount image_tiles) {
  const std::uint64_t passes = step.ImageTilePasses().Value();
  const std::uint64_t tiles = image_tiles.Value();
  const std::uint64_t before =
      rendered_.fetch_add(passes, std::memory_order_relaxed);
  if (progress_ != nullptr && tiles > 0) {
    progress_->Add(((before + passes) / tiles) - (before / tiles));
  }
  if (feed_ != nullptr) {
    feed_->Rendered(step);
  }
}

base::quantity::PassCount PassCounter::taken() const {
  return base::quantity::PassCount(
      std::min(next_.load(std::memory_order_relaxed), count_.Value()));
}

}  // namespace umbra::contract::pass
