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
// 4. Preview converts a small image to ACEScg once, and finds the pixel of it
//    that each column and each row of the data window shows. Show then
//    writes it into the color vars' pixels that hold no sample.

#include "film_display.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/buffer_layout.h"
#include "umbra/contract/product/film_value.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/coordinator/image/display.h"
#include "umbra/coordinator/image/film_color.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {
namespace {

// One axis of an image, across or down: its resolution, and its data
// window's first pixel and end along it.
struct Axis {
  std::int32_t resolution = 0;
  std::int32_t first = 0;
  std::int32_t end = 0;
};

// The pixel of the small image that each pixel of the product's data window
// shows along one axis, counted from the small image's first: the one at the
// same fraction of the resolution, within the small image's data window.
// `image` has a resolution above 0, and `small` a data window of a pixel at
// least.
std::vector<std::size_t> Along(const Axis& image, const Axis& small) {
  std::vector<std::size_t> along;
  const double scale = static_cast<double>(small.resolution) /
                       static_cast<double>(image.resolution);
  for (std::int32_t pixel = image.first; pixel < image.end; ++pixel) {
    const auto landing = static_cast<std::int64_t>(
        std::floor((static_cast<double>(pixel) + 0.5) * scale));
    along.push_back(static_cast<std::size_t>(
        std::clamp<std::int64_t>(landing, small.first, small.end - 1) -
        small.first));
  }
  return along;
}

}  // namespace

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

void FilmDisplay::Preview(const SmallImage& small) {
  const contract::product::PixelWindow& window = small.image.window;
  if (window.IsEmpty() || product_->resolution.at(0) <= 0 ||
      product_->resolution.at(1) <= 0) {
    small_.reset();
    return;
  }
  Shown shown{
      .pixels = std::vector<float>(small.pixels.size()),
      .columns = Along(
          {
              .resolution = product_->resolution.at(0),
              .first = product_->window.first.x(),
              .end = product_->window.end.x(),
          },
          {
              .resolution = small.image.resolution.at(0),
              .first = window.first.x(),
              .end = window.end.x(),
          }),
      .rows = Along(
          {
              .resolution = product_->resolution.at(1),
              .first = product_->window.first.y(),
              .end = product_->window.end.y(),
          },
          {
              .resolution = small.image.resolution.at(1),
              .first = window.first.y(),
              .end = window.end.y(),
          }),
      .width = static_cast<std::size_t>(window.width()),
  };
  image::ShowPlane(contract::product::FilmValue::kXyz, small.pixels,
                   shown.pixels);
  small_ = std::move(shown);
}

void FilmDisplay::Show(std::span<const float> film) {
  for (std::size_t index = 0; index < pixels_.size(); ++index) {
    const std::optional<Plane>& plane = planes_.at(index);
    std::vector<float>& pixels = pixels_.at(index);
    if (plane.has_value() && plane->offset + pixels.size() <= film.size()) {
      image::ShowPlane(plane->value, film.subspan(plane->offset, pixels.size()),
                       pixels);
    }
  }
  if (small_.has_value()) {
    ShowSmallImage(*small_, film);
  }
  display_->Update(product_->window);
}

void FilmDisplay::ShowSmallImage(const Shown& small,
                                 std::span<const float> film) {
  // The count plane starts the film, one float per pixel.
  const std::size_t pixels = small.columns.size() * small.rows.size();
  if (pixels == 0 || (!film.empty() && film.size() < pixels)) {
    small_.reset();
    return;
  }
  const std::span<const float> counts = film.first(film.empty() ? 0 : pixels);
  for (std::size_t index = 0; index < pixels_.size(); ++index) {
    const std::optional<Plane>& plane = planes_.at(index);
    if (plane.has_value() &&
        plane->value == contract::product::FilmValue::kXyz) {
      ShowSmallImageIn(small, counts, pixels_.at(index));
    }
  }
  if (IsCovered(counts)) {
    small_.reset();
  }
}

void FilmDisplay::ShowSmallImageIn(const Shown& small,
                                   std::span<const float> counts,
                                   std::span<float> var) {
  constexpr std::size_t kChannels = contract::pass::kSmallImageChannels.Value();
  const std::size_t pixels = small.columns.size() * small.rows.size();
  const std::size_t channels = var.size() / pixels;
  for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
    if (!counts.empty() && counts.subspan(pixel, 1).front() > 0.0F) {
      continue;
    }
    const std::size_t from =
        (small.rows.at(pixel / small.columns.size()) * small.width) +
        small.columns.at(pixel % small.columns.size());
    const std::span<const float> color =
        std::span(small.pixels).subspan(from * kChannels, kChannels);
    std::ranges::copy(color.first(std::min(kChannels, channels)),
                      var.subspan(pixel * channels).begin());
  }
}

bool FilmDisplay::IsCovered(std::span<const float> counts) {
  return !counts.empty() && std::ranges::none_of(counts, [](float count) {
    return count == 0.0F;
  });
}

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
