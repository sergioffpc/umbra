// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The merge of the devices' films into the render buffers, and of two films
// of one product into one; see include/umbra/device/host_film.h.
//
// 1. MergeFilms folds the films into the render buffers one after another,
//    in the devices' order, with the running mean of
//    include/umbra/device/film.h: a film of m passes taken into buffers
//    that hold the mean of n is a batch of m samples taken into a mean of
//    n, so the result is the count-weighted mean of the films, and the
//    first film is copied as it is.
// 2. The passes of each film taken in are read with its means, under its
//    lock, so the ranges merged are exactly the passes the merged means
//    average.
// 3. TakeFilms is MergeFilms that empties each film under the same lock,
//    and HostFilm::AddMeans folds a hand-over into what a film holds with
//    the same running mean.

#include "umbra/device/host_film.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::device {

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

void HostFilm::AddMeans(std::span<float> means, std::uint64_t held,
                        std::span<const float> added, std::uint64_t passes) {
  const PassCounts counts{.before = held, .batch = passes};
  for (const auto& [value, mean] : std::views::zip(means, added)) {
    value = UpdateMean(value, mean, counts);
  }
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

std::uint64_t TakeFilms(std::span<HostFilm> films, const FilmLayout& layout,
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
  for (HostFilm& film : films) {
    film.Take(merge);
  }
  return merged;
}

}  // namespace umbra::device
