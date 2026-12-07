// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The folds of two films of one product, pixel by pixel, and the merge of
// the devices' films into render buffers; see
// include/umbra/device/host_film.h.
//
// 1. FoldPixels dispatches on the plane's fold kind. A plane of means folds
//    value by value with the running mean of include/umbra/device/film.h,
//    each pixel's c values weighted by that pixel's counts, n and m, read
//    once per pixel; a plane of ranked entries, which no film holds yet, is
//    left alone.
// 2. FoldFilm folds every var plane first, then sums the counts: the
//    planes read the counts the two films held before the fold, so they
//    must not change before the last plane has folded.
// 3. MergeFilms folds the films into the render buffers one after another,
//    in the devices' order, as FoldFilm does: the first film is copied as
//    it is, counts included, so the result is the count-weighted mean of
//    the films, pixel by pixel.
// 4. The passes of each film taken in are read with its means, under its
//    lock, so the ranges merged are exactly the passes the merged means
//    average. TakeFilms is MergeFilms that empties each film under the
//    same lock.

#include "umbra/device/host_film.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/image.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::device {
namespace {

// Folds `added` into `held`, writing `into`, which may be `held`: the
// values of `channels` per pixel of a plane of means, as many pixels as
// `counts` gives, each weighted by its counts.
void FoldMeans(std::uint32_t channels, std::span<const float> held,
               std::span<const float> added, const PixelCounts& counts,
               std::span<float> into) {
  std::size_t first = 0;
  for (const auto& [before, batch_count] :
       std::views::zip(counts.held, counts.added)) {
    const PassCounts weights{
        .before = SamplesOf(before),
        .batch = SamplesOf(batch_count),
    };
    for (const auto& [out, mean, batch] : std::views::zip(
             into.subspan(first, channels), held.subspan(first, channels),
             added.subspan(first, channels))) {
      out = UpdateMean(mean, batch, weights);
    }
    first += channels;
  }
}

// Writes into `into` each pixel's count, the sum of `held`'s and `added`'s;
// `into` may be `held`.
void AddCounts(std::span<const float> held, std::span<const float> added,
               std::span<float> into) {
  for (const auto& [out, before, batch] : std::views::zip(into, held, added)) {
    out = static_cast<float>(SamplesOf(before) + SamplesOf(batch));
  }
}

}  // namespace

void FoldPixels(const FilmPlane& plane, std::span<const float> held,
                std::span<const float> added, const PixelCounts& counts,
                std::span<float> into) {
  switch (plane.fold) {
    case FoldKind::kMean:
      FoldMeans(plane.channels, held, added, counts, into);
      return;
    case FoldKind::kRankedEntries:
      // No film holds a plane of ranked entries: PlanFilm refuses one until
      // a var gives it its fold.
      return;
  }
}

void FoldFilm(std::span<float> into, std::span<const float> added,
              const FilmLayout& layout) {
  const auto pixels = static_cast<std::size_t>(layout.pixels);
  const PixelCounts counts{
      .held = into.first(pixels),
      .added = added.first(pixels),
  };
  for (const FilmPlane& plane : layout.Planes()) {
    const auto offset = static_cast<std::size_t>(plane.offset);
    const std::size_t floats = pixels * plane.channels;
    FoldPixels(plane, into.subspan(offset, floats),
               added.subspan(offset, floats), counts,
               into.subspan(offset, floats));
  }
  AddCounts(counts.held, counts.added, into.first(pixels));
}

std::uint64_t MergeFilm(const FilmView& film, std::uint64_t merged,
                        const FilmLayout& layout, const FilmBuffers& into) {
  const auto pixels = static_cast<std::size_t>(layout.pixels);
  if (film.passes == 0 || film.means.size() < pixels ||
      into.counts.size() < pixels) {
    return 0;
  }
  const std::span<const float> counts = film.means.first(pixels);
  for (const auto& [var, plane] : std::views::zip(into.vars, layout.Planes())) {
    if (plane.offset + var.pixels.size() > film.means.size()) {
      continue;
    }
    const std::span<const float> means =
        film.means.subspan(plane.offset, var.pixels.size());
    if (merged == 0) {
      std::ranges::copy(means, var.pixels.begin());
    } else {
      FoldPixels(plane, var.pixels, means,
                 {.held = into.counts.first(pixels), .added = counts},
                 var.pixels);
    }
  }
  if (merged == 0) {
    std::ranges::copy(counts, into.counts.begin());
  } else {
    AddCounts(into.counts.first(pixels), counts, into.counts.first(pixels));
  }
  return film.passes;
}

std::uint64_t MergeFilms(std::span<const HostFilm> films,
                         const FilmLayout& layout, const FilmBuffers& into,
                         PassRanges* UMBRA_NULLABLE ranges) {
  std::uint64_t merged = 0;
  const auto merge = [&](const FilmView& view) {
    const std::uint64_t taken = MergeFilm(view, merged, layout, into);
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

std::uint64_t TakeFilms(std::span<HostFilm> films, const FilmLayout& layout,
                        const FilmBuffers& into,
                        PassRanges* UMBRA_NULLABLE ranges) {
  std::uint64_t merged = 0;
  const auto merge = [&](const FilmView& view) {
    const std::uint64_t taken = MergeFilm(view, merged, layout, into);
    merged += taken;
    if (ranges != nullptr && taken > 0 && view.ranges != nullptr) {
      ranges->Add(*view.ranges);
    }
  };
  for (HostFilm& film : films) {
    film.Take(merge);
  }
  return merged;
}

}  // namespace umbra::device
