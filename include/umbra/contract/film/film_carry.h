// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node carries its host films' memory from a product frame to
// the next frame of the same product. Why it does is in
// include/umbra/contract/film/host_film.h, "From frame to frame".
//
// A render node syncs one frame ahead
// (docs/adr/0036-frames-render-one-after-another.md). So the next frame's
// product frame usually begins while the frame before still renders. Its
// films are made then, with no memory. The frame before's films give theirs
// up only once that product frame is done with them: every device has left
// it, and its last partial film is sent. FilmCarry pairs the two:
//
// 1. Begin: a product frame begins. Its films take the memory that the
//    product's frame before left, if that frame ended already. They become
//    the product's films.
// 2. End: a product frame ends. Its films give their memory up.
//    a. When a later product frame of the product has begun, its films
//       take the memory, film by film in the devices' order.
//    b. When none has, the memory waits for the next Begin of the product.
//    c. When the next frame has no such product (Keep), the memory is
//       freed.
// 3. Keep: a frame begins, with its number of products. The memory waiting
//    for a product beyond them is freed.
//
// A film that a device has handed over to before it is given the memory
// keeps its own (HostFilm::Reuse). So the carry never holds two films'
// memory for one device and product, and a render node's peak memory does
// not change. The first frame of a product finds no memory, and allocates
// its films.

#pragma once

#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/host_film.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::film {

// The host films' memory of a render node's products, carried from each
// product frame to the next frame of the product. It is thread-safe. The
// render node's session calls it from one thread, as it prepares and
// finishes the products.
class FilmCarry {
 public:
  // Begins a product frame of `product`, whose films are `films`, one per
  // device in the devices' order. They take the memory the product's frame
  // before left, if any. `films` outlive End of the same product frame.
  void Begin(base::quantity::ProductIndex product, std::span<HostFilm> films)
      UMBRA_EXCLUDES(mutex_);

  // Ends the product frame of `product` whose films are `films`, given to
  // Begin. Its films give their memory up, as the file description says.
  // The caller calls it once nothing writes or reads the films any more.
  void End(base::quantity::ProductIndex product, std::span<HostFilm> films)
      UMBRA_EXCLUDES(mutex_);

  // Says that the frame about to begin has `products` products. The memory
  // of a product beyond them is freed, now or as its product frame ends.
  void Keep(base::quantity::ProductCount products) UMBRA_EXCLUDES(mutex_);

 private:
  // What the carry holds of one product.
  struct Carried {
    // The films of the product's latest product frame to begin. Empty once
    // that frame has ended.
    std::span<HostFilm> latest;
    // The memory that the product's last product frame to end left, one per
    // device, for the product's next Begin.
    std::vector<FilmStorage> waiting;
  };

  // The product `product`, which the carry makes room for.
  [[nodiscard]] Carried& Of(base::quantity::ProductIndex product)
      UMBRA_REQUIRES(mutex_);

  // Held while the carry is read or changed.
  std::mutex mutex_;
  // The products, by index.
  std::vector<Carried> products_ UMBRA_GUARDED_BY(mutex_);
  // The products of the frame about to begin, once Keep has said.
  std::optional<base::quantity::ProductCount> kept_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
