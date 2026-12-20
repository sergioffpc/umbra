// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a render node takes the sample passes of a frame's render products,
// and where their films go. The render node does not count each product's
// passes itself:
// - The coordinator node hands out every product's passes in blocks.
// - The render node's devices render each product batch by batch, from a
//   counter (include/umbra/contract/pass/pass_counter.h). The product's
//   PassFeed feeds the counter.
// - Each device hands its device film over by swap and zero when a partial
//   film is due (include/umbra/contract/film/host_film.h). PartialFilms merges
//   what the devices handed over into the partial film.
// - The render node sends the partial film to the coordinator node. The
//   coordinator node folds the partial films into one product film per product,
//   and denoises and writes it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/pass/pass_counter.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/product/frame_parameters.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::pass {

// What sends a partial film. It is given the film's buffers and its pass
// ranges, both valid during the call only. The buffers hold each pixel's
// count, and the planes of the vars in the layout's order. The planes hold
// the mean of the passes of the ranges.
using FilmSink = std::function<void(const film::FilmBuffers& film,
                                    const film::PassRanges& ranges)>;

// The device films that a render node's devices hand over for one render
// product, one HostFilm per device, and the partial films made of them.
// - Ask has every device hand its film over after the batch it renders.
// - Take merges what the devices handed over since the last Take, each pixel
//   weighted by its counts. It merges into the render buffers of the
//   product's vars, and into a count plane of its own. It then empties the
//   films, so each pass reaches one partial film only.
//
// PartialFilms is thread-safe. Takes are serialized, and a device may hand
// over while a take merges. HandedOver waits for neither.
class PartialFilms {
 public:
  // The partial films of the devices' `films`, laid out as `layout`. They
  // merge into the buffers of `vars`, in the layout's order. PartialFilms
  // asks for the hand-overs through `requests`, which the devices' frame
  // parameters answer. All four outlive it. The layout is read only from the
  // first take on.
  PartialFilms(std::span<film::HostFilm> films UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const film::FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::span<const product::FilmVar> vars
                   UMBRA_LIFETIME_CAPTURE_BY_THIS,
               product::CopyRequest& requests UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : films_(films), layout_(&layout), vars_(vars), requests_(&requests) {}

  // Asks every device to hand its film over after the batch it renders.
  void Ask() { requests_->Raise(); }

  // Merges the films handed over since the last take into the vars'
  // buffers and the counts, and empties the films. When the partial film
  // holds a pass, `send` sends it before the next take may write the
  // buffers. Returns the passes the partial film holds: 0 when no device has
  // handed a pass over since the last take. The first take allocates the
  // counts, off the hot path.
  base::quantity::PassCount Take(const FilmSink& send) UMBRA_EXCLUDES(mutex_);

  // The passes the devices have handed over since the last take. The next
  // take sends these, and any handed over meanwhile. It takes no lock, so it
  // never waits for a hand-over or a take. It counts each hand-over and take
  // that happens before it. While one is in progress on another thread, it
  // counts that film's passes from before it.
  [[nodiscard]] base::quantity::PassCount HandedOver() const;

 private:
  // The device films, one per device. See the constructor.
  std::span<film::HostFilm> films_;
  // The layout of every film. See the constructor.
  const film::FilmLayout* layout_;
  // The vars whose render buffers a take merges into. See the constructor.
  std::span<const product::FilmVar> vars_;
  // What Ask raises for the devices to answer. See the constructor.
  product::CopyRequest* requests_;
  // Held while a take merges and sends.
  std::mutex mutex_;
  // The partial film's count plane: one float per pixel of the layout,
  // which no render buffer holds.
  std::vector<float> counts_ UMBRA_GUARDED_BY(mutex_);
};

// The passes of the products of the frame a render starts, and their films,
// when another machine hands the passes out. The render's host threads call
// its methods, outside the hot path.
class ProductPasses {
 public:
  ProductPasses() = default;
  ProductPasses(const ProductPasses&) = delete;
  ProductPasses& operator=(const ProductPasses&) = delete;
  ProductPasses(ProductPasses&&) = delete;
  ProductPasses& operator=(ProductPasses&&) = delete;
  virtual ~ProductPasses() = default;

  // The feed from which the devices take the passes of `product`, a product
  // of the starting frame. The feed outlives the product's render.
  // It is null when the frame has no such product, as the machine that
  // hands the passes out knows the frame. The render then fails.
  [[nodiscard]] virtual PassFeed* UMBRA_NULLABLE
  FeedOf(base::quantity::ProductIndex product) = 0;

  // Called when the devices are about to render `product`. They
  // hand their films over to `films`, which outlives the render until
  // Finished. Returns what tells the devices when a partial film is due. The
  // returned FilmSchedule outlives the render.
  [[nodiscard]] virtual product::FilmSchedule& Rendering(
      base::quantity::ProductIndex product, PartialFilms& films) = 0;

  // Called when every device has returned from `product`. What
  // the devices handed over since the last partial film is the product's
  // last. Finished takes it from the PartialFilms given to Rendering. Once
  // Finished returns, it no longer uses those PartialFilms, nor a film being
  // sent, so the caller may free them. It is called once per product that
  // Rendering was called for, on the thread that finishes the frame.
  virtual void Finished(base::quantity::ProductIndex product) = 0;
};

}  // namespace umbra::contract::pass

UMBRA_ASSUME_NONNULL_END
