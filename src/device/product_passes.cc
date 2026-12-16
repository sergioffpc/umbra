// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's partial films. See include/umbra/device/product_passes.h.
//
// A take holds one lock while it sizes the count plane for the layout,
// merges the device films, and sends the merge. So no other take writes the
// render buffers or the counts while they are sent.

#include "umbra/device/product_passes.h"

#include <cstddef>
#include <cstdint>
#include <mutex>

#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::device {

std::uint32_t PartialFilms::Take(const FilmSink& send) {
  const std::scoped_lock lock(mutex_);
  counts_.resize(static_cast<std::size_t>(layout_->pixels));
  const FilmBuffers buffers{.counts = counts_, .vars = vars_};
  PassRanges ranges;
  const std::uint32_t taken = TakeFilms(films_, *layout_, buffers, &ranges);
  if (taken > 0) {
    send(buffers, ranges);
  }
  return taken;
}

std::uint32_t PartialFilms::HandedOver() const {
  std::uint32_t passes = 0;
  for (const HostFilm& film : films_) {
    film.Read([&passes](const FilmView& view) { passes += view.passes; });
  }
  return passes;
}

}  // namespace umbra::device
