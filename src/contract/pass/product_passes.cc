// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node takes a partial film, and how it counts what the next one
// will hold. include/umbra/contract/pass/product_passes.h says what a partial
// film is.
//
// 1. Take holds one lock from start to end. It sizes the count plane for the
//    layout, merges the device films, and sends the merge. So no other take
//    writes the render buffers or the counts while they are sent.
// 2. HandedOver adds up the passes of each device's film. A film keeps that
//    count beside its lock (HostFilm::passes), so HandedOver takes no lock. A
//    thread that holds another lock may call it, and waits for no device's
//    hand-over.

#include "umbra/contract/pass/product_passes.h"

#include <cstddef>
#include <mutex>

#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"

namespace umbra::contract::pass {

base::quantity::ImageTilePassTotal PartialFilms::Take(const FilmSink& send) {
  const std::scoped_lock lock(mutex_);
  counts_.resize(static_cast<std::size_t>(layout_->pixels.Value()));
  const film::FilmBuffers buffers{.counts = counts_, .vars = vars_};
  film::ZonePasses passes;
  const base::quantity::ImageTilePassTotal taken =
      film::TakeFilms(films_, *layout_, buffers, &passes);
  if (taken > base::quantity::ImageTilePassTotal()) {
    send(buffers, passes, *tiles_);
  }
  return taken;
}

base::quantity::ImageTilePassTotal PartialFilms::HandedOver() const {
  base::quantity::ImageTilePassTotal passes;
  for (const film::HostFilm& film : films_) {
    passes += film.passes();
  }
  return passes;
}

}  // namespace umbra::contract::pass
