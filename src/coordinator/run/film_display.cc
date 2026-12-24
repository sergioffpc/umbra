// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the product film of a product frame reaches the display.
// src/coordinator/run/film_display.h says why it is copied.
//
// 1. Find the plane of each render var in the film. A plane holds one var for
//    all the pixels (include/umbra/contract/film/film_layout.h). The planes
//    follow the order of the product's slots. A slot that no device renders has
//    none, and is skipped.
// 2. Give each render var a buffer of its own, for the pixels of the data
//    window. The display views these buffers from Begin to End.
// 3. Show fills each buffer from its plane, with light converted to ACEScg.
//    Then it tells the display that the whole window has changed.

#include "film_display.h"

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/image/film_color.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

FilmDisplay::FilmDisplay(image::Display& display,
                         const contract::product::RenderProduct& product,
                         std::span<const contract::product::BufferSlot> slots,
                         const contract::film::FilmLayout& layout)
    : display_(&display), product_(&product) {
  UMBRA_EXPECTS(
      slots.size() >= product.vars.size(),
      "every var has a slot, the first ones (contract::product::LayoutOf)");
  const auto pixels = static_cast<std::size_t>(product.window.width()) *
                      static_cast<std::size_t>(product.window.height());
  std::size_t plane = 0;
  for (std::size_t index = 0; index < product.vars.size(); ++index) {
    const contract::product::RenderVar& var = product.vars.at(index);
    planes_.emplace_back();
    const contract::product::RenderVarTraits& traits =
        contract::product::RenderVarOf(slots.subspan(index, 1).front().source);
    if (traits.rendered.has_value()) {
      planes_.back() = Plane{
          .offset = layout.storage.at(plane).offset.Position(),
          .value = traits.film,
      };
      ++plane;
    }
    pixels_.emplace_back(pixels * var.channels.Value(), 0.0F);
  }
  for (std::size_t index = 0; index < product.vars.size(); ++index) {
    vars_.push_back(
        {.var = &product.vars.at(index), .pixels = pixels_.at(index)});
  }
  display_->Begin(product, vars_);
}

FilmDisplay::~FilmDisplay() { display_->End(); }

void FilmDisplay::Show(std::span<const float> film) {
  for (std::size_t index = 0; index < pixels_.size(); ++index) {
    const std::optional<Plane>& plane = planes_.at(index);
    std::vector<float>& pixels = pixels_.at(index);
    if (plane.has_value() && plane->offset + pixels.size() <= film.size()) {
      image::ShowPlane(plane->value, film.subspan(plane->offset, pixels.size()),
                       pixels);
    }
  }
  display_->Update(product_->window);
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
