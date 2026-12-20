// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's partial films. See
// include/umbra/contract/pass/product_passes.h.
//
// A take holds one lock while it sizes the count plane for the layout,
// merges the device films, and sends the merge. So no other take writes the
// render buffers or the counts while they are sent.
//
// HandedOver sums each film's count of passes, which the film keeps beside
// its lock (HostFilm::passes). It takes no lock. So a thread that holds
// another lock may call it, and waits for no device's hand-over.

#include "umbra/contract/pass/product_passes.h"

#include <cstddef>
#include <mutex>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"

namespace umbra::contract::pass {

base::quantity::PassCount PartialFilms::Take(const FilmSink& send) {
  const std::scoped_lock lock(mutex_);
  counts_.resize(static_cast<std::size_t>(layout_->pixels.Value()));
  const film::FilmBuffers buffers{.counts = counts_, .vars = vars_};
  film::PassRanges ranges;
  const base::quantity::PassCount taken =
      film::TakeFilms(films_, *layout_, buffers, &ranges);
  if (taken > base::quantity::PassCount()) {
    send(buffers, ranges);
  }
  return taken;
}

base::quantity::PassCount PartialFilms::HandedOver() const {
  base::quantity::PassCount passes;
  for (const film::HostFilm& film : films_) {
    passes += film.passes();
  }
  return passes;
}

}  // namespace umbra::contract::pass
