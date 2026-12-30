// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a film's layout is planned, once per render product, on the host.
// include/umbra/contract/film/film_layout.h explains the film and its planes.
//
// 1. Refuse a product in three cases:
//    a. it has more vars than a FilmLayout holds planes;
//    b. it has a var of ranked entries, which no fold takes;
//    c. it takes more samples per pixel than a count holds.
// 2. Count the pixels of the data window, w·h. An empty window has 0. The count
//    plane starts the film, and takes one float per pixel.
// 3. Lay out the vars' planes after it, in the order of the vars. Each plane
//    starts where the one before ends, and takes w·h·c floats, with c its
//    channels. The end of the last plane is the size of the film.
//
// LayoutOver lays the planes of a layout out again in the same way, over
// another number of pixels.

#include "umbra/contract/film/film_layout.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>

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

FilmLayout LayoutOver(const FilmLayout& layout,
                      base::quantity::PixelCount pixels) {
  FilmLayout over = layout;
  over.pixels = pixels;
  over.floats = FloatsOf(pixels, base::quantity::ChannelCount(1));
  for (FilmPlane& plane : std::span(over.storage).first(over.count.Value())) {
    plane.offset = FilmFloatIndex() + over.floats;
    over.floats += FloatsOf(pixels, plane.channels);
  }
  return over;
}

bool HasPlaneOf(const FilmLayout& layout, product::VarSource source) {
  return std::ranges::any_of(layout.Planes(), [&](const FilmPlane& plane) {
    return plane.source == source;
  });
}

}  // namespace umbra::contract::film
