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
//    block for a worker is cut, under a lock, from the last returned range
//    when there is one, else taken as a batch, and its passes are added to
//    those held; counting passes as rendered, or returning them, takes them
//    off, and taking off more than are held is a fault that ends the
//    process, since a pass would then render twice or never. A device that
//    finds the counter exhausted takes the lock and cuts its batch from a
//    returned range, waiting while there is none and passes are held, then
//    tells the counter's watcher, which waits for the counter to be spent.
// 2. MergeFilms folds the films into the render buffers one after another,
//    in the devices' order, with the running mean of
//    include/umbra/device/film.h: a film of m passes taken into buffers
//    that hold the mean of n is a batch of m samples taken into a mean of
//    n, so the result is the count-weighted mean of the films, and the
//    first film is copied as it is.

#include "umbra/device/device.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <ranges>
#include <span>
#include <string_view>

#include "umbra/core/log.h"
#include "umbra/core/progress.h"
#include "umbra/core/safety.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/film.h"
#include "umbra/device/render_data.h"

namespace umbra::device {

std::size_t Primvar::Count() const {
  // A primvar holds either floats or integers, `components` per value; a
  // primvar with no components holds no value.
  const std::size_t numbers = floats.size() + integers.size();
  return components == 0 ? 0 : numbers / components;
}

PassCounter::PassCounter(std::uint32_t samples_per_pixel,
                         core::ProgressPhase* UMBRA_NULLABLE progress)
    : count_(std::max(samples_per_pixel, 1U)), progress_(progress) {}

PassCounter::PassCounter(std::uint32_t samples_per_pixel, PassFeed& feed)
    : count_(std::max(samples_per_pixel, 1U)), feed_(&feed) {}

PassBatch PassCounter::TakeBlock(std::uint32_t size) {
  const std::scoped_lock lock(returns_mutex_);
  const PassBatch block =
      returned_.empty() ? Take(std::max(size, 1U)) : CutReturned(size);
  held_ += block.size();
  return block;
}

void PassCounter::Return(PassBatch range) {
  if (range.IsEmpty()) {
    return;
  }
  {
    const std::scoped_lock lock(returns_mutex_);
    Release(range.size(), "returned");
    returned_.push_back(range);
  }
  returns_changed_.notify_all();
}

void PassCounter::Count(std::uint64_t passes) {
  if (progress_ != nullptr) {
    progress_->Add(passes);
  }
  {
    const std::scoped_lock lock(returns_mutex_);
    Release(passes, "counted");
  }
  returns_changed_.notify_all();
}

bool PassCounter::IsSpent() const {
  const std::scoped_lock lock(returns_mutex_);
  return returned_.empty() && held_ == 0 &&
         next_.load(std::memory_order_relaxed) >= count_;
}

void PassCounter::ForgetHeld() {
  {
    const std::scoped_lock lock(returns_mutex_);
    held_ = 0;
  }
  returns_changed_.notify_all();
}

PassBatch PassCounter::TakeReturned(std::uint32_t size) {
  // Locked and unlocked by hand, around the wait, so that the analysis of
  // the lock follows it; the condition variable waits on the mutex itself.
  returns_mutex_.lock();
  while (returned_.empty() && held_ > 0) {
    returns_changed_.wait(returns_mutex_);
  }
  const PassBatch batch = returned_.empty()
                              ? PassBatch{.first = count_, .end = count_}
                              : CutReturned(size);
  returns_mutex_.unlock();
  // After the unlock: the watcher calls the counter under a lock of its
  // own, which a call made under returns_mutex_ would take in the opposite
  // order.
  if (PassWatcher* UMBRA_NULLABLE watcher =
          watcher_.load(std::memory_order_acquire);
      watcher != nullptr) {
    watcher->OnCounterChanged();
  }
  return batch;
}

void PassCounter::Release(std::uint64_t passes, std::string_view what) {
  if (passes > held_) {
    core::Log(core::LogLevel::kFatal, core::LogComponent::kDevice,
              std::format("the pass counter: {} passes {}, but only {} held",
                          passes, what, held_));
    std::abort();
  }
  held_ -= passes;
}

PassBatch PassCounter::CutReturned(std::uint32_t size) {
  PassBatch& range = returned_.back();
  const std::uint32_t passes = std::min(std::max(size, 1U), range.size());
  const PassBatch batch{.first = range.first, .end = range.first + passes};
  range.first += passes;
  if (range.IsEmpty()) {
    returned_.pop_back();
  }
  return batch;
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

std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout,
                         std::span<const FilmVar> vars) {
  std::uint64_t merged = 0;
  for (const HostFilm& film : films) {
    film.Read([&](const FilmView& view) {
      merged += MergeFilm(view, merged, layout, vars);
    });
  }
  return merged;
}

Device::~Device() = default;

CommitFigures Device::last_commit() const { return {}; }

bool Device::IsCounted() const { return true; }

}  // namespace umbra::device
