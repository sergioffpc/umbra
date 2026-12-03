// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the sample passes of a frame's render products come from, and where
// their merged films go, when the counter of each product is not on this
// machine: on a render node of a distributed render, the coordinator hands
// out every product's passes in blocks, and folds the films the render
// node sends it into one film per product. The render node's devices still
// render each product as a local render's do, batch by batch from a
// counter (include/umbra/device/pass_counter.h), but the counter is fed by
// the product's PassFeed, and the merge of their films, which a local
// render denoises and writes, goes back to the coordinator instead.

#ifndef UMBRA_DEVICE_PRODUCT_PASSES_H_
#define UMBRA_DEVICE_PRODUCT_PASSES_H_

#include <cstddef>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// The passes of the products of the frame a render starts, and their films
// once merged, when another machine hands the passes out. Its methods are
// called from the render's host threads, outside the hot path.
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

  // Every device has returned from the `index`th product, and their films
  // are merged into `planes`, the planes of its film in its layout's order
  // (include/umbra/device/film.h), which hold the mean of the passes of
  // `ranges`: none when no device rendered a pass. Called once per
  // product, in their order, on the thread that finishes the frame; the
  // planes are valid only during the call.
  virtual void Merged(std::size_t index, std::span<const FilmVar> planes,
                      const PassRanges& ranges) = 0;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_PRODUCT_PASSES_H_
