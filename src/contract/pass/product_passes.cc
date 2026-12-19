// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's partial films. See
// include/umbra/contract/pass/product_passes.h.
//
// A take holds one lock while it sizes the count plane for the layout,
// merges the device films, and sends the merge. So no other take writes the
// render buffers or the counts while they are sent.

#include "umbra/contract/pass/product_passes.h"

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"

namespace umbra::contract::pass {

std::uint32_t PartialFilms::Take(const FilmSink& send) {
  const std::scoped_lock lock(mutex_);
  counts_.resize(static_cast<std::size_t>(layout_->pixels));
  const film::FilmBuffers buffers{.counts = counts_, .vars = vars_};
  film::PassRanges ranges;
  const std::uint32_t taken =
      film::TakeFilms(films_, *layout_, buffers, &ranges);
  if (taken > 0) {
    send(buffers, ranges);
  }
  return taken;
}

std::uint32_t PartialFilms::HandedOver() const {
  std::uint32_t passes = 0;
  for (const film::HostFilm& film : films_) {
    film.Read([&passes](const film::FilmView& view) { passes += view.passes; });
  }
  return passes;
}

}  // namespace umbra::contract::pass
