// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The display: it shows the images of a render while they render. This file is
// the interface that a viewer implements. umbra has one viewer behind it, the
// program tev (apps/umbra/tev.h).
//
// The problem. A render may take hours. A wrong camera or a missing lamp shows
// after a few samples per pixel, and nobody wants to wait for the file to see
// it. umbra renders an image in sample passes, each one more sample of every
// pixel (include/umbra/contract/pass/image_tile_counter.h). So the whole image
// is there early on, only noisy, and the noise fades as the passes add up.
//
// The solution. The coordinator node, the process that directs the render, adds
// up what the render nodes send into a product film, the image so far
// (include/umbra/contract/film/film_layout.h). Each time it has added
// something, it copies the product film for the display, and tells the display
// (src/coordinator/run/film_display.h). A render with two products, a beauty
// and an aux image, gives for example these calls:
//
//   beauty   Begin ─ Update ─ Update ─ End
//   aux                                 Begin ─ Update ─ End
//            ────────────────────────────────────────────────▶ time
//
// One product shows at a time. Its End comes once its film holds every pass, or
// when the run stops before that.
//
// What does not show. The denoised color is computed from the whole image,
// after the product's End (include/umbra/coordinator/image/denoiser.h). So a
// denoised var stays black on the display. So does any other var that no device
// renders (include/umbra/contract/product/render_vars.h).

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Shows the products while they render, one product at a time. The coordinator
// node makes the calls one at a time, from the thread that adds up the films:
// 1. Begin, as a product starts showing.
// 2. Update, for the whole data window, each time the vars' pixels hold the
//    mean of more passes. The last one comes when they hold every pass. A
//    guided frame's first Updates may show the small image of its learning
//    phase instead, enlarged, where no pass has come yet
//    (src/coordinator/run/film_display.h).
// 3. End, once the product has every pass, or once the run stops.
//
// The calls return nothing, so a display never makes a render fail. A display
// that cannot show, such as one whose viewer was closed, stops on its own.
// The coordinator node waits for each call to return.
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
  // Says that the pixels of `region`, a part of the product's data window or
  // all of it, have changed. They hold the mean of more samples than before,
  // or a small image of the learning phase.
  virtual void Update(const contract::product::PixelWindow& region) = 0;
  // Says that the product shows no longer, and that its pixels are about to
  // go.
  virtual void End() = 0;
};

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
