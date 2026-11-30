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
//    anything else could take a pass.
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
#include <ranges>
#include <span>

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

void PassCounter::ContinueWith(PassFeed& rest) {
  // Release, so that a device that sees `rest` sees it whole.
  rest_.store(&rest, std::memory_order_release);
  // Between the store and whatever takes a pass after the call: with the
  // fence of TakeRest, either a device that took its batch before that pass
  // sees the store, or that pass is taken after the device's last Take, which
  // found every pass taken, and so is empty. Either way no pass leaves the
  // counter, to come back, for a device that will not see where it comes
  // back to.
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

PassBatch PassCounter::TakeRest(std::uint32_t size) {
  // Between the device's last Take and its look at rest_: see ContinueWith.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  PassFeed* UMBRA_NULLABLE const rest = rest_.load(std::memory_order_acquire);
  if (rest == nullptr) {
    return {.first = count_, .end = count_};
  }
  return rest->Take(size);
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
