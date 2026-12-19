// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node shows a product frame on the display
// (include/umbra/coordinator/image/display.h). It shows its own product film,
// never a render node's film.
//
// The product film holds two buffers that swap at the end of each fold
// (include/umbra/contract/film/product_film.h). So the display cannot view it
// directly. Instead, between two folds, the coordinator node copies the current
// buffer into pixels the display owns:
//
// - one buffer per render var of the product;
// - light converted to ACEScg on the way
//   (include/umbra/coordinator/image/film_color.h).
//
// The display shows those pixels until the next copy. The coordinator node
// copies once per folded film. That is at most one copy every film interval T
// per render node. Each copy is small next to the fold itself.
//
// The denoised color has no plane in the film. So it shows nothing on the
// coordinator node's display. The product frame has left the display by the
// time the frame is denoised.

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
  // Shows `product` on `display`. The film's `layout` holds a plane for each
  // of `slots` that a device renders, in order. The product's render vars
  // are the first slots. All four arguments outlive the FilmDisplay.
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

  // Copies `film`, the product frame's folded film, into the display's
  // pixels. `film` has the layout's size. Then the display shows the whole
  // data window.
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
