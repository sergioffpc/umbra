// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film's layout, planned on the host once per render product.
//
// The film, its planes and its running mean are explained in
// include/umbra/contract/film/film_layout.h.
//
// 1. Refuse a product in three cases:
//    a. more vars than a FilmLayout holds planes;
//    b. a var of ranked entries, which no fold takes;
//    c. more samples per pixel than a count holds.
// 2. Count the data window's pixels, w·h, or 0 for an empty window. These
//    are the count plane's floats, which start the film.
// 3. Lay the vars' planes out after the count plane, in the order of the
//    vars. Each plane starts where the one before ends, and takes w·h·c
//    floats. Their total is the film's size.

#include "umbra/contract/film/film_layout.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::film {

std::optional<FilmLayout> PlanFilm(const product::FrameParameters& frame) {
  if (frame.vars.size() > kMaxFilmPlanes ||
      frame.samples_per_pixel > kMostSamplesCounted ||
      std::ranges::contains(frame.vars, product::FoldKind::kRankedEntries,
                            &product::FilmVar::fold)) {
    return std::nullopt;
  }
  const product::PixelWindow& window = frame.image.window;
  const base::quantity::PixelCount pixels(
      static_cast<std::uint64_t>(std::max(window.width(), 0)) *
      static_cast<std::uint64_t>(std::max(window.height(), 0)));
  FilmLayout layout;
  layout.pixels = pixels;
  layout.floats = FloatsOf(pixels, base::quantity::ChannelCount(1));
  for (const product::FilmVar& var : frame.vars) {
    layout.storage.at(layout.count.Value()) = {
        .offset = FilmFloatIndex() + layout.floats,
        .channels = var.channels,
        .source = var.source,
        .fold = var.fold,
    };
    layout.count += PlaneCount(1);
    layout.floats += FloatsOf(pixels, var.channels);
  }
  return layout;
}

}  // namespace umbra::contract::film
