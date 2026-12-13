// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a product frame's folded film reaches a display; why it is copied is
// in src/coordinator/film_display.h.
//
// 1. Walk the product's slots as the film lays them out: each slot a device
//    renders has the next plane, at its offset in the film; the product's
//    vars are the first slots.
// 2. Give each var a buffer of its own of the data window's pixels, which
//    the display views from Begin to End.
// 3. Show copies each var's plane into its buffer, then updates the whole
//    window.

#include "film_display.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/film_layout.h"
#include "umbra/render/buffer_layout.h"
#include "umbra/render/display.h"
#include "umbra/render/render_product.h"
#include "umbra/render/render_vars.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

FilmDisplay::FilmDisplay(render::Display& display,
                         const render::RenderProduct& product,
                         std::span<const render::BufferSlot> slots,
                         const device::FilmLayout& layout)
    : display_(&display), product_(&product) {
  const auto pixels = static_cast<std::size_t>(product.window.width()) *
                      static_cast<std::size_t>(product.window.height());
  std::size_t plane = 0;
  for (std::size_t index = 0; index < product.vars.size(); ++index) {
    const render::RenderVar& var = product.vars.at(index);
    const bool rendered =
        index < slots.size() &&
        render::RenderVarOf(slots.subspan(index, 1).front().source)
            .rendered.has_value();
    offsets_.push_back(rendered ? std::optional(static_cast<std::size_t>(
                                      layout.storage.at(plane).offset))
                                : std::nullopt);
    plane += rendered ? 1 : 0;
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
    const std::optional<std::size_t> offset = offsets_.at(index);
    std::vector<float>& pixels = pixels_.at(index);
    if (offset.has_value() && *offset + pixels.size() <= film.size()) {
      std::ranges::copy(film.subspan(*offset, pixels.size()), pixels.begin());
    }
  }
  display_->Update(product_->window);
}

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
