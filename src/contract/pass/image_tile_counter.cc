// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the counter hands out zones of image tiles, and how it is stopped.
// include/umbra/contract/pass/image_tile_counter.h says what the counter is.
//
// 1. Without a feed, a device takes the next image tiles of the image, as
//    many as its limit lets, with every pass. A compare-and-swap loop takes
//    them: when another device has moved the counter meanwhile, the loop cuts
//    the zone again from there.
// 2. With a feed, the feed gives the zone.
// 3. A stopped counter hands out nothing. It tells its feed, if any, which then
//    gives nothing either.

#include "umbra/contract/pass/image_tile_counter.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/zone_size.h"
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

ImageTileCounter::ImageTileCounter(
    base::quantity::SampleCount samples_per_pixel,
    base::diagnostic::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(PassesToCount(samples_per_pixel)), progress_(progress) {}

ImageTileCounter::ImageTileCounter(
    base::quantity::SampleCount samples_per_pixel, PassFeed& feed)
    : count_(PassesToCount(samples_per_pixel)), feed_(&feed) {}

void ImageTileCounter::Stop() {
  stopped_.store(true, std::memory_order_relaxed);
  if (feed_ != nullptr) {
    feed_->OnCounterStopped();
  }
}

TakenZone ImageTileCounter::TakeZone(product::Zone image,
                                     const ZoneLimit& limit, FeedIdle& idle) {
  if (IsStopped()) {
    return {};
  }
  if (feed_ != nullptr) {
    return feed_->TakeZone(image, limit, idle);
  }
  return TryTakeZone(image, limit);
}

TakenZone ImageTileCounter::TryTakeZone(product::Zone image,
                                        const ZoneLimit& limit) {
  if (IsStopped()) {
    return {};
  }
  if (feed_ != nullptr) {
    return feed_->TryTakeZone(limit);
  }
  const film::PassBatch passes{
      .first = base::quantity::PassIndex(),
      .end = base::quantity::PassIndex() + count_,
  };
  const std::uint64_t tiles = image.size().Value();
  std::uint64_t next = next_block_.load(std::memory_order_relaxed);
  while (next < tiles) {
    const base::quantity::ImageTileCount size =
        limit.Of(base::quantity::ImageTileCount(
                     static_cast<std::uint32_t>(tiles - next)),
                 passes.size());
    // On failure, the exchange reloads `next`, and the loop cuts the zone
    // again from there.
    if (next_block_.compare_exchange_weak(next, next + size.Value(),
                                          std::memory_order_relaxed)) {
      const base::quantity::ImageTileIndex first =
          image.first +
          base::quantity::ImageTileCount(static_cast<std::uint32_t>(next));
      return {.zone = {.first = first, .end = first + size}, .passes = passes};
    }
  }
  handed_out_.store(true, std::memory_order_relaxed);
  return {};
}

base::quantity::ImageTilePassTotal ImageTileCounter::WorkAtHand(
    product::Zone image) const {
  if (feed_ != nullptr) {
    return feed_->WorkAtHand();
  }
  const std::uint64_t tiles = image.size().Value();
  const std::uint64_t next =
      std::min(next_block_.load(std::memory_order_relaxed), tiles);
  return base::quantity::ImageTilePassTotal((tiles - next) * count_.Value());
}

AfterRefusal ImageTileCounter::AwaitChange(FeedIdle& idle) {
  return feed_ != nullptr ? feed_->AwaitChange(idle) : AfterRefusal::kLeave;
}

void ImageTileCounter::Rendered(const TakenZone& step,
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

}  // namespace umbra::contract::pass
