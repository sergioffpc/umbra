// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A render node's partial films; see include/umbra/device/product_passes.h.
// A take merges the devices' films and sends the merge under one lock, so
// that no other take writes the render buffers while they are sent.

#include "umbra/device/product_passes.h"

#include <cstdint>
#include <mutex>

#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"

namespace umbra::device {

std::uint64_t PartialFilms::Take(const FilmSink& send) {
  const std::scoped_lock lock(mutex_);
  PassRanges ranges;
  const std::uint64_t taken = TakeFilms(films_, *layout_, vars_, &ranges);
  if (taken > 0) {
    send(vars_, ranges);
  }
  return taken;
}

std::uint64_t PartialFilms::HandedOver() const {
  std::uint64_t passes = 0;
  for (const HostFilm& film : films_) {
    film.Read([&passes](const FilmView& view) { passes += view.passes; });
  }
  return passes;
}

}  // namespace umbra::device
