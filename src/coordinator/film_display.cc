// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product frame's folded film reaches the display. Why the film is
// copied is in src/coordinator/film_display.h.
//
// 1. Walk the product's slots in the film's order. Each slot a device
//    renders has the next plane, at its offset in the film. The product's
//    render vars are the first slots.
// 2. Give each render var a buffer of its own, of the data window's pixels.
//    The display views the buffers from Begin to End.
// 3. Show fills each render var's buffer from its plane, with light
//    converted to ACEScg. Then it updates the whole window.

#include "film_display.h"

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/display.h"
#include "umbra/render/film_color.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

FilmDisplay::FilmDisplay(render::Display& display,
                         const render::RenderProduct& product,
                         std::span<const render::BufferSlot> slots,
                         const device::FilmLayout& layout)
    : display_(&display), product_(&product) {
  UMBRA_EXPECTS(slots.size() >= product.vars.size(),
                "every var has a slot, the first ones (render::LayoutOf)");
  const auto pixels = static_cast<std::size_t>(product.window.width()) *
                      static_cast<std::size_t>(product.window.height());
  std::size_t plane = 0;
  for (std::size_t index = 0; index < product.vars.size(); ++index) {
    const render::RenderVar& var = product.vars.at(index);
    planes_.emplace_back();
    const render::RenderVarTraits& traits =
        render::RenderVarOf(slots.subspan(index, 1).front().source);
    if (traits.rendered.has_value()) {
      planes_.back() = Plane{
          .offset = static_cast<std::size_t>(layout.storage.at(plane).offset),
          .value = traits.film,
      };
      ++plane;
    }
    pixels_.emplace_back(pixels * var.channels, 0.0F);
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
      render::ShowPlane(plane->value,
                        film.subspan(plane->offset, pixels.size()), pixels);
    }
  }
  display_->Update(product_->window);
}

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
