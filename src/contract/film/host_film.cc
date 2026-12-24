// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How two films of one product are folded, and how the host films are merged
// into render buffers. include/umbra/contract/film/host_film.h explains why.
//
// 1. FoldPixels folds one plane, as its fold kind says.
//    a. In a plane of means, each value folds alone, with the running mean of
//       include/umbra/contract/film/film_layout.h. The counts n and m of a
//       pixel are read once for all its channels.
//    b. A plane of ranked entries is left alone. No film holds one.
// 2. FoldFilm folds every var plane first, and adds up the counts last. The
//    planes need the counts from before the fold, so those must not change
//    until the last plane has folded.
// 3. TakeFilms folds the films into the render buffers one after another, in
//    the devices' order. It copies the first film as it is, counts included.
// 4. TakeFilms reads a film's means and its passes, and empties the film, all
//    under one hold of the film's lock. So the ranges it gives are exactly the
//    passes that the merged means average.
// 5. Release moves the film's two vectors out, and clears its passes. Reuse
//    moves vectors in only when the film has no memory and holds no pass.
//    Memory that is refused is freed as Reuse returns, after the lock.
// 6. Every call that changes a film's ranges also stores how many passes they
//    are in an atomic, before it releases the lock. passes() reads only that.

#include "umbra/contract/film/host_film.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <mutex>
#include <ranges>
#include <span>
#include <utility>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::film {
namespace {

// Folds `added` into `held`, and writes the result to `into`, which may be
// `held`. The spans hold a plane of means with `channels` values per pixel.
// They hold as many pixels as `counts` gives. Each pixel is weighted by its
// counts.
void FoldMeans(base::quantity::ChannelCount channels,
               std::span<const float> held, std::span<const float> added,
               const PixelCounts& counts, std::span<float> into) {
  const std::size_t floats = channels.Value();
  std::size_t first = 0;
  for (const auto& [before, batch_count] :
       std::views::zip(counts.held, counts.added)) {
    const PassCounts weights{
        .before = SamplesOf(before),
        .batch = SamplesOf(batch_count),
    };
    for (const auto& [out, mean, batch] : std::views::zip(
             into.subspan(first, floats), held.subspan(first, floats),
             added.subspan(first, floats))) {
      out = UpdateMean(mean, batch, weights);
    }
    first += floats;
  }
}

// Writes each pixel's count into `into`: the sum of its counts in `held`
// and `added`. `into` may be `held`.
void AddCounts(std::span<const float> held, std::span<const float> added,
               std::span<float> into) {
  for (const auto& [out, before, batch] : std::views::zip(into, held, added)) {
    out = CountOf(SamplesOf(before) + SamplesOf(batch));
  }
}

}  // namespace

void FoldPixels(const FilmPlane& plane, std::span<const float> held,
                std::span<const float> added, const PixelCounts& counts,
                std::span<float> into) {
  switch (plane.fold) {
    case product::FoldKind::kMean:
      FoldMeans(plane.channels, held, added, counts, into);
      return;
    case product::FoldKind::kRankedEntries:
      // No film holds a plane of ranked entries. PlanFilm refuses a product
      // with a var that folds this way.
      return;
  }
}

void FoldFilm(std::span<float> into, std::span<const float> added,
              const FilmLayout& layout) {
  const auto pixels = static_cast<std::size_t>(layout.pixels.Value());
  const PixelCounts counts{
      .held = into.first(pixels),
      .added = added.first(pixels),
  };
  for (const FilmPlane& plane : layout.Planes()) {
    const std::size_t offset = plane.offset.Position();
    const auto floats = static_cast<std::size_t>(
        FloatsOf(layout.pixels, plane.channels).Value());
    FoldPixels(plane, into.subspan(offset, floats),
               added.subspan(offset, floats), counts,
               into.subspan(offset, floats));
  }
  AddCounts(counts.held, counts.added, into.first(pixels));
}

base::quantity::PassCount MergeFilm(const FilmView& film,
                                    base::quantity::PassCount merged,
                                    const FilmLayout& layout,
                                    const FilmBuffers& into) {
  constexpr base::quantity::PassCount kNone;
  const auto pixels = static_cast<std::size_t>(layout.pixels.Value());
  if (film.passes == kNone || film.means.size() < pixels ||
      into.counts.size() < pixels) {
    return kNone;
  }
  const std::span<const float> counts = film.means.first(pixels);
  for (const auto& [var, plane] : std::views::zip(into.vars, layout.Planes())) {
    if (plane.offset.Position() + var.pixels.size() > film.means.size()) {
      continue;
    }
    const std::span<const float> means =
        film.means.subspan(plane.offset.Position(), var.pixels.size());
    if (merged == kNone) {
      std::ranges::copy(means, var.pixels.begin());
    } else {
      FoldPixels(plane, var.pixels, means,
                 {.held = into.counts.first(pixels), .added = counts},
                 var.pixels);
    }
  }
  if (merged == kNone) {
    std::ranges::copy(counts, into.counts.begin());
  } else {
    AddCounts(into.counts.first(pixels), counts, into.counts.first(pixels));
  }
  return film.passes;
}

FilmStorage HostFilm::Release() {
  const std::scoped_lock lock(mutex_);
  ranges_.Clear();
  Publish();
  return {
      .means = std::exchange(means_, {}),
      .added = std::exchange(added_, {}),
  };
}

void HostFilm::Publish() {
  passes_.store(ranges_.passes(), std::memory_order_release);
}

void HostFilm::Reuse(FilmStorage storage) {
  const std::scoped_lock lock(mutex_);
  if (means_.capacity() != 0 || added_.capacity() != 0 ||
      ranges_.passes() > base::quantity::PassCount()) {
    return;
  }
  means_ = std::move(storage.means);
  added_ = std::move(storage.added);
}

base::quantity::PassCount TakeFilms(std::span<HostFilm> films,
                                    const FilmLayout& layout,
                                    const FilmBuffers& into,
                                    PassRanges* UMBRA_NULLABLE ranges) {
  base::quantity::PassCount merged;
  const auto merge = [&](const FilmView& view) {
    const base::quantity::PassCount taken =
        MergeFilm(view, merged, layout, into);
    merged += taken;
    if (ranges != nullptr && taken > base::quantity::PassCount() &&
        view.ranges != nullptr) {
      ranges->Add(*view.ranges);
    }
  };
  for (HostFilm& film : films) {
    film.Take(merge);
  }
  return merged;
}

}  // namespace umbra::contract::film
