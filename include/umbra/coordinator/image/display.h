// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The display, which shows the render products while they render. This
// file is umbra's interface to a viewer. The tev display implements it
// (apps/umbra/tev.h).
//
// Two kinds of render feed the display:
// - A local render feeds it from its render buffers. The render merges the
//   device films into them every few hundred milliseconds
//   (src/render/frontend/delegate/render_pass.cc).
// - The coordinator node of a distributed render feeds it from the product
//   film. The coordinator node reads the product film between two folds
//   (include/umbra/coordinator/run/coordinator_node.h).
//
// Either way, the display shows the whole data window. Its noise clears as
// the sample passes go.

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Shows the products while they render, one product at a time. The render
// makes one call at a time, from a thread of its own:
// 1. Begin, as a product starts showing.
// 2. Update, for the whole window, each time the vars' pixels hold the mean
//    of more passes. Update comes once more when they hold the product's
//    last pass. It comes again once a denoise has filled the denoised vars.
// 3. End, once the product has rendered or failed.
//
// A display never fails a render. A display that cannot show stops on its
// own.
class Display {
 public:
  Display() = default;
  Display(const Display&) = delete;
  Display& operator=(const Display&) = delete;
  Display(Display&&) = delete;
  Display& operator=(Display&&) = delete;
  virtual ~Display();

  // Starts showing `product`. `vars` holds every var of the product, in its
  // order. Their pixels stay valid until End.
  virtual void Begin(const contract::product::RenderProduct& product,
                     std::span<const contract::product::RenderedVar> vars) = 0;
  // Says that the pixels of `region` have changed. `region` lies within the
  // product's data window. Its pixels hold the mean of more samples, or are
  // final.
  virtual void Update(const contract::product::PixelWindow& region) = 0;
  // Says that the product has rendered, or failed.
  virtual void End() = 0;
};

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
