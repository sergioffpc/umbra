// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film's layout, planned on the host once per render product.
//
// The film, its planes and how pixels accumulate are explained in
// include/umbra/device/film.h.
//
// 1. Refuse a product with more vars than a FilmLayout holds planes.
// 2. Count the data window's pixels, w·h, 0 for an empty window.
// 3. Lay the planes out in the order of the vars, each starting where the
//    one before ends and taking w·h·c floats; their total is the film's
//    size.

#include "umbra/device/film.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "umbra/device/frame_parameters.h"
#include "umbra/device/image.h"

namespace umbra::device {

std::optional<FilmLayout> PlanFilm(const FrameParameters& frame) {
  if (frame.vars.size() > kMaxFilmPlanes) {
    return std::nullopt;
  }
  const PixelWindow& window = frame.image.window;
  const std::uint64_t pixels =
      static_cast<std::uint64_t>(std::max(window.width(), 0)) *
      static_cast<std::uint64_t>(std::max(window.height(), 0));
  FilmLayout layout;
  for (const FilmVar& var : frame.vars) {
    layout.storage.at(layout.count) = {
        .offset = layout.floats,
        .channels = var.channels,
        .source = var.source,
    };
    ++layout.count;
    layout.floats += pixels * var.channels;
  }
  return layout;
}

}  // namespace umbra::device
