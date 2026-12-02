// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The pass counter every device takes a render product's sample passes
// from, the merge of the devices' films into the render buffers, and the
// out-of-line members of device.h and render_data.h. Devices take passes in
// batches from one shared counter, and the merge weighs each film by its
// passes; see include/umbra/device/device.h.
//
// 1. The counter holds the product's samples per pixel, at least one, and
//    hands out batches with PassCounter::Take, inline in the header. A
//    device that finds every pass taken looks once for what follows the
//    counter, and takes from it if there is anything; ContinueWith and
//    that look each pass a sequentially consistent fence, so that a
//    device either sees what follows or took its last empty batch before
//    anything else could take a pass. A stopped counter hands out nothing,
//    and tells what follows it, which then gives nothing either.
// 2. MergeFilms folds the films into the render buffers one after another,
//    in the devices' order, with the running mean of
//    include/umbra/device/film.h: a film of m passes taken into buffers
//    that hold the mean of n is a batch of m samples taken into a mean of
//    n, so the result is the count-weighted mean of the films, and the
//    first film is copied as it is. The passes of each film taken in are
//    read with its means, under its lock, so the ranges merged are exactly
//    the passes the merged means average.
// 3. PassRanges keeps its ranges sorted by their first pass: a batch is
//    inserted where it belongs, then merged with the range before it and
//    those after it that it touches or overlaps, so that no two ranges
//    touch.

#include "umbra/device/device.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/film.h"
#include "umbra/device/render_data.h"
#include "umbra/device/worker_figures.h"

namespace umbra::device {

PassRanges::PassRanges(std::initializer_list<PassBatch> ranges) {
  for (const PassBatch& range : ranges) {
    Add(range);
  }
}

void PassRanges::Add(PassBatch batch) {
  if (batch.IsEmpty()) {
    return;
  }
  // The first range that ends at or after the batch's first pass: the
  // first the batch may touch.
  const auto first =
      std::ranges::lower_bound(ranges_, batch.first, {}, &PassBatch::end);
  // Past the last range the batch touches.
  auto last = first;
  while (last != ranges_.end() && last->first <= batch.end) {
    ++last;
  }
  if (first == last) {
    ranges_.insert(first, batch);
    passes_ += batch.size();
    return;
  }
  const PassBatch merged{
      .first = std::min(batch.first, first->first),
      .end = std::max(batch.end, std::prev(last)->end),
  };
  for (auto range = first; range != last; ++range) {
    passes_ -= range->size();
  }
  passes_ += merged.size();
  *first = merged;
  ranges_.erase(std::next(first), last);
}

void PassRanges::Reserve(std::size_t ranges) { ranges_.reserve(ranges); }

void PassRanges::Add(const PassRanges& other) {
  for (const PassBatch& range : other.ranges_) {
    Add(range);
  }
}

bool operator==(const PassRanges& left, const PassRanges& right) {
  return std::ranges::equal(left.ranges_, right.ranges_,
                            [](const PassBatch& one, const PassBatch& other) {
                              return one.first == other.first &&
                                     one.end == other.end;
                            });
}

std::size_t Primvar::Count() const {
  // A primvar holds either floats or integers, `components` per value; a
  // primvar with no components holds no value.
  const std::size_t numbers = floats.size() + integers.size();
  return components == 0 ? 0 : numbers / components;
}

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

std::uint64_t MergeFilm(const FilmView& film, std::uint64_t merged,
                        const FilmLayout& layout,
                        std::span<const FilmVar> vars) {
  if (film.passes == 0) {
    return 0;
  }
  const PassCounts counts{.before = merged, .batch = film.passes};
  for (const auto& [var, plane] : std::views::zip(vars, layout.Planes())) {
    if (plane.offset + var.pixels.size() > film.means.size()) {
      continue;
    }
    const std::span<const float> means =
        film.means.subspan(plane.offset, var.pixels.size());
    for (const auto& [value, mean] : std::views::zip(var.pixels, means)) {
      value = UpdateMean(value, mean, counts);
    }
  }
  return film.passes;
}

std::vector<float> CombineFilms(const FilmView& first, const FilmView& second) {
  if (first.passes == 0) {
    return {second.means.begin(), second.means.end()};
  }
  std::vector<float> combined(first.means.begin(), first.means.end());
  if (second.passes == 0) {
    return combined;
  }
  const PassCounts counts{.before = first.passes, .batch = second.passes};
  for (const auto& [value, mean] : std::views::zip(combined, second.means)) {
    value = UpdateMean(value, mean, counts);
  }
  return combined;
}

std::expected<void, core::Error> AddFilm(HostFilm& film,
                                         const HostFilm& again) {
  std::vector<float> means;
  PassRanges ranges;
  std::uint64_t added = 0;
  const auto add_ranges = [&ranges](const FilmView& view) {
    if (view.ranges != nullptr) {
      ranges.Add(*view.ranges);
    }
  };
  film.Read([&](const FilmView& before) {
    again.Read([&](const FilmView& after) {
      added = after.passes;
      means = CombineFilms(before, after);
      add_ranges(before);
      add_ranges(after);
    });
  });
  if (added == 0) {
    return {};
  }
  return film.Write(means.size(), ranges, [&means](std::span<float> into) {
    std::ranges::copy(means, into.begin());
    return std::expected<void, core::Error>();
  });
}

std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout,
                         std::span<const FilmVar> vars,
                         PassRanges* UMBRA_NULLABLE ranges) {
  std::uint64_t merged = 0;
  const auto merge = [&](const FilmView& view) {
    const std::uint64_t taken = MergeFilm(view, merged, layout, vars);
    merged += taken;
    if (ranges != nullptr && taken > 0 && view.ranges != nullptr) {
      ranges->Add(*view.ranges);
    }
  };
  for (const HostFilm& film : films) {
    film.Read(merge);
  }
  return merged;
}

Device::~Device() = default;

CommitFigures Device::last_commit() const { return {}; }

std::vector<WorkerFigures> Device::last_commit_workers() const { return {}; }

RemoteWorkers* UMBRA_NULLABLE Device::remote_workers() { return nullptr; }

bool Device::IsCounted() const { return true; }

}  // namespace umbra::device
