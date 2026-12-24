// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node shows a product frame on the display, the viewer in
// which a user watches the image render
// (include/umbra/coordinator/image/display.h).
//
// The problem. The image so far is in the product film, but the viewer cannot
// read it there. The film has two buffers, which trade places at the end of
// each fold (include/umbra/contract/film/product_film.h). So the memory that
// the viewer reads would change under it. And the film holds light as CIE XYZ,
// while the display shows ACEScg, two ways to write a color in three numbers
// (include/umbra/coordinator/image/film_color.h).
//
// The solution. After each film folded, the coordinator node copies the image
// into pixels that belong to the display, one buffer per render var. It
// converts the light on the way. The viewer reads those pixels until the next
// copy. Each render node sends a film of the product at most about every T
// (include/umbra/coordinator/run/film_interval.h), so there are few copies.
//
// The denoised color shows nothing here. It is made only once the frame is
// whole, and the product frame has left the display by then.

#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/coordinator/image/display.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// One product frame on the display. The constructor calls the display's
// Begin, and the destructor calls its End.
class FilmDisplay {
 public:
  // Shows `product` on `display`. `slots` are the render buffers of the
  // product. Its render vars are the first ones. `layout` says where the film
  // holds each slot that a device renders. All four arguments outlive the
  // FilmDisplay.
  FilmDisplay(image::Display& display UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const contract::product::RenderProduct& product
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::span<const contract::product::BufferSlot> slots,
              const contract::film::FilmLayout& layout);
  FilmDisplay(const FilmDisplay&) = delete;
  FilmDisplay& operator=(const FilmDisplay&) = delete;
  FilmDisplay(FilmDisplay&&) = delete;
  FilmDisplay& operator=(FilmDisplay&&) = delete;
  // Ends the display of the product frame.
  ~FilmDisplay();

  // Copies `film`, the current buffer of the product film, into the display's
  // pixels. Then the display shows the whole data window.
  void Show(std::span<const float> film);

 private:
  // The display, which outlives the FilmDisplay.
  image::Display* display_;
  // The product, which outlives the FilmDisplay.
  const contract::product::RenderProduct* product_;
  // Where a render var's plane lies in the film, and what it holds.
  struct Plane {
    // The plane's first float in the film.
    std::size_t offset = 0;
    // What the plane's values are, and so how they convert for display.
    contract::product::FilmValue value = contract::product::FilmValue::kAsShown;
  };
  // Each render var's plane, in the product's order. None for a render var
  // that no device renders.
  std::vector<std::optional<Plane>> planes_;
  // Each render var's pixels, which the display shows.
  std::vector<std::vector<float>> pixels_;
  // The render vars as the display sees them, over pixels_.
  std::vector<contract::product::RenderedVar> vars_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
