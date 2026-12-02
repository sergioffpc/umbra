// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The merge of a distributed render's films in the order of their session
// ids; see include/umbra/remote/films.h.
//
// 1. VarsOver cuts the film into its planes, in order, each from its
//    offset to the next plane's, or to the end of the film.
// 2. MergeInSessionOrder sorts the films by session id, then folds them
//    into `into` one after another with device::MergeFilm, the running mean
//    of include/umbra/device/film.h, so the first film of any pass is
//    copied and each later one weighed in by its passes.

#include "umbra/remote/films.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"

namespace umbra::remote {

std::vector<device::FilmVar> VarsOver(const device::FilmLayout& layout,
                                      std::span<float> film) {
  const std::span<const device::FilmPlane> planes = layout.Planes();
  // Where each plane ends: where the next begins, or with the film.
  std::vector<std::uint64_t> ends;
  ends.reserve(planes.size());
  for (const device::FilmPlane& next :
       planes.subspan(std::min<std::size_t>(1, planes.size()))) {
    ends.push_back(next.offset);
  }
  ends.push_back(layout.floats);
  std::vector<device::FilmVar> vars;
  vars.reserve(planes.size());
  for (const auto& [plane, end] : std::views::zip(planes, ends)) {
    vars.push_back({
        .source = plane.source,
        .pixels = film.subspan(plane.offset, end - plane.offset),
        .channels = plane.channels,
    });
  }
  return vars;
}

std::uint64_t MergeInSessionOrder(std::span<const SessionFilm> films,
                                  const device::FilmLayout& layout,
                                  std::span<float> into) {
  std::vector<const SessionFilm*> ordered;
  ordered.reserve(films.size());
  for (const SessionFilm& film : films) {
    ordered.push_back(&film);
  }
  std::ranges::sort(ordered, {}, &SessionFilm::session);
  const std::vector<device::FilmVar> vars = VarsOver(layout, into);
  std::uint64_t merged = 0;
  for (const SessionFilm* film : ordered) {
    merged += device::MergeFilm(film->film, merged, layout, vars);
  }
  return merged;
}

}  // namespace umbra::remote
