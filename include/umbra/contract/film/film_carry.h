// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The film carry: how a render node gives the memory of a finished frame's
// films to the next frame. A render node is a machine that renders. This file
// owns the film carry.
//
// The problem. A render node keeps a HostFilm for each device and render
// product, which is an image file (include/umbra/contract/film/host_film.h). It
// may take hundreds of megabytes, and getting that much new memory is slow. The
// next frame usually needs films of the same size, so it could use the same
// memory. But the two frames overlap. While frame N still renders, the render
// node already prepares frame N+1
// (docs/adr/0036-frames-render-one-after-another.md). The films of N+1 are made
// before the films of N are done.
//
// The solution. The films of N+1 start with no memory. When frame N is done
// with its films, the FilmCarry moves their memory over. A frame is done with
// the films of a product once every device has left the product, and its last
// partial film is sent:
//
//   frame N      renders ───────────────▶ last film sent
//                                               │ memory
//   frame N+1          begins, no memory ───────┴─▶ renders
//
// The memory goes from one product to the same product of the next frame, and
// from each device to the same device. The carry has three calls:
//
// 1. Keep: a frame is about to begin, and has a number of products. Memory that
//    waits for a product beyond them is freed, since no later film would take
//    it.
// 2. Begin: a product of the frame begins, with its films. If memory waits for
//    that product, the films take it.
// 3. End: a product of a frame is done, and its films give their memory up.
//    a. If the next frame has begun the product, its films take the memory.
//    b. If not, the memory waits for the next Begin.
//    c. If the next frame has no such product, the memory is freed.
//
// A device may hand its film over before the memory arrives. The HostFilm then
// got memory of its own, and keeps it, and the memory that arrives is freed
// (HostFilm::Reuse). So no film ever holds the memory of two. The first frame
// finds no memory waiting, and its films get new memory.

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

// Carries the memory of the host films from each product frame to the next
// frame of the product. A product frame is one product of one frame. The class
// is thread-safe. The render node's session calls it from one thread, as it
// prepares and finishes the products.
class FilmCarry {
 public:
  // Begins a product frame of `product`, whose films are `films`, one per
  // device in the devices' order. They take the memory that waits for the
  // product, if any. `films` outlive End of the same product frame.
  void Begin(base::quantity::ProductIndex product, std::span<HostFilm> films)
      UMBRA_EXCLUDES(mutex_);

  // Ends the product frame of `product` whose films are `films`, given to
  // Begin. Its films give their memory up. The caller calls it once nothing
  // writes or reads the films any more.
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

  // Held while the carry is read or changed. The carry takes and gives the
  // storage of the films under it, so it comes before a film's lock
  // (include/umbra/contract/film/host_film.h).
  std::mutex mutex_;
  // The products, by index.
  std::vector<Carried> products_ UMBRA_GUARDED_BY(mutex_);
  // The products of the frame about to begin, once Keep has said.
  std::optional<base::quantity::ProductCount> kept_ UMBRA_GUARDED_BY(mutex_);
};

}  // namespace umbra::contract::film

UMBRA_ASSUME_NONNULL_END
