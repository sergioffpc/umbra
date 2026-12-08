// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the sample passes of a frame's render products come from, and where
// their films go, since the count of each product's passes is not on the
// render node: the coordinator hands out every product's passes in blocks,
// and folds the partial films the render node sends it into one film per
// product, which it denoises and writes. The render node's devices render
// each product batch by batch from a counter
// (include/umbra/device/pass_counter.h), fed by the product's PassFeed, and
// their films go back to the coordinator a partial film at a time: each
// device hands its film over when one is due, swap and zero
// (include/umbra/device/host_film.h), and PartialFilms merges what they
// handed over into the partial film.

#ifndef UMBRA_DEVICE_PRODUCT_PASSES_H_
#define UMBRA_DEVICE_PRODUCT_PASSES_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// What sends a partial film: given its buffers, each pixel's count and the
// planes of its vars in its layout's order, which hold the mean of the
// passes of its ranges, both valid during the call only.
using FilmSink =
    std::function<void(const FilmBuffers& film, const PassRanges& ranges)>;

// The films a render node's devices hand over for one render product, one
// HostFilm per device, and the partial films made of them: Ask has every
// device hand its film over after the batch it renders, and Take merges
// what they handed over since the last Take, each pixel weighted by its
// counts, into the render buffers of the product's vars and a count plane
// of its own, and empties the films, so that each pass reaches one partial
// film only. Thread-safe: takes are serialized, and a device hands over
// while a take merges.
class PartialFilms {
 public:
  // The partial films of the devices' `films`, laid out as `layout`, merged
  // into the buffers of `vars`, in the layout's order, the hand-overs asked
  // for through `requests`, which the devices' frame parameters answer;
  // all outlive it. The layout is read only from the first take on.
  PartialFilms(std::span<HostFilm> films UMBRA_LIFETIME_CAPTURE_BY_THIS,
               const FilmLayout& layout UMBRA_LIFETIME_CAPTURE_BY_THIS,
               std::span<const FilmVar> vars UMBRA_LIFETIME_CAPTURE_BY_THIS,
               CopyRequest& requests UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : films_(films), layout_(&layout), vars_(vars), requests_(&requests) {}

  // Asks every device to hand its film over after the batch it renders.
  void Ask() { static_cast<void>(requests_->Raise()); }

  // Merges the films handed over since the last take into the vars'
  // buffers and the counts, empties them, and has `send` send the partial
  // film when it holds a pass, before the next take may write the buffers.
  // Gives the passes it holds: 0 when no device has handed a pass over
  // since. The first take allocates the counts, off the hot path.
  std::uint64_t Take(const FilmSink& send) UMBRA_EXCLUDES(mutex_);

  // The passes the devices have handed over since the last take: what the
  // next take would send, but for hand-overs meanwhile.
  [[nodiscard]] std::uint64_t HandedOver() const;

 private:
  std::span<HostFilm> films_;
  const FilmLayout* layout_;
  std::span<const FilmVar> vars_;
  CopyRequest* requests_;
  // Held while a take merges and sends.
  std::mutex mutex_;
  // The partial film's count plane: one float per pixel of the layout,
  // which no render buffer holds.
  std::vector<float> counts_ UMBRA_GUARDED_BY(mutex_);
};

// The passes of the products of the frame a render starts, and their films,
// when another machine hands the passes out. Its methods are called from
// the render's host threads, outside the hot path.
class ProductPasses {
 public:
  ProductPasses() = default;
  ProductPasses(const ProductPasses&) = delete;
  ProductPasses& operator=(const ProductPasses&) = delete;
  ProductPasses(ProductPasses&&) = delete;
  ProductPasses& operator=(ProductPasses&&) = delete;
  virtual ~ProductPasses() = default;

  // The feed the devices take the passes of the `index`th product of the
  // frame starting from, which outlives its render; null when the frame has
  // no such product, as the one who hands the passes out knows it: the
  // render then fails.
  [[nodiscard]] virtual PassFeed* UMBRA_NULLABLE FeedOf(std::size_t index) = 0;

  // The devices are about to render the `index`th product, handing their
  // films over to `films`, which outlives the render until Finished: gives
  // what tells them when a partial film is due, which outlives the render.
  [[nodiscard]] virtual FilmSchedule& Rendering(std::size_t index,
                                                PartialFilms& films) = 0;

  // Every device has returned from the `index`th product: what they handed
  // over since the last partial film is the last of the product, which it
  // takes from the PartialFilms given to Rendering, and uses no more once
  // it returns, a film being sent included, so that the caller may free
  // them. Called once per product Rendering was called for, on the thread
  // that finishes the frame.
  virtual void Finished(std::size_t index) = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_PRODUCT_PASSES_H_
