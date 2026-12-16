// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator of a distributed render shows a product frame on a
// display (include/umbra/render/display.h): from its own folded film,
// never from a render node. The film it folds into is one of two that swap
// at the end of each fold (include/umbra/coordinator/film_fold.h), so the
// display cannot view it: between two folds, the current film is copied
// into pixels of the display's own, one buffer per var of the product, its
// light converted to ACEScg on the way
// (include/umbra/render/film_color.h), and the display shows those until the
// next copy. The copy is of the floats
// of a film, once per film folded, at most one every T per render node,
// small against the fold itself. A denoised var has no plane in the film:
// it shows nothing on the coordinator's display, whose product frame has
// left it by the time the frame is denoised.

#pragma once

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

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// One product frame on a display, from Begin, at its construction, to End,
// at its destruction.
class FilmDisplay {
 public:
  // Shows `product` on `display`: its film lays out, as `layout`, the
  // planes of those of `slots` a device renders, in their order, the
  // product's vars' slots first. All outlive it.
  FilmDisplay(render::Display& display UMBRA_LIFETIME_CAPTURE_BY_THIS,
              const render::RenderProduct& product
                  UMBRA_LIFETIME_CAPTURE_BY_THIS,
              std::span<const render::BufferSlot> slots,
              const device::FilmLayout& layout);
  FilmDisplay(const FilmDisplay&) = delete;
  FilmDisplay& operator=(const FilmDisplay&) = delete;
  FilmDisplay(FilmDisplay&&) = delete;
  FilmDisplay& operator=(FilmDisplay&&) = delete;
  // Ends the display of the product frame.
  ~FilmDisplay();

  // Copies `film`, the product frame's folded film, of the layout's floats,
  // into the display's pixels, and has it show the whole data window.
  void Show(std::span<const float> film);

 private:
  render::Display* display_;
  const render::RenderProduct* product_;
  // Where a var's plane starts in the film, and what it holds.
  struct Plane {
    std::size_t offset = 0;
    render::FilmValue value = render::FilmValue::kAsShown;
  };
  // Each var's plane, in the product's order; none for a var a device does
  // not render.
  std::vector<std::optional<Plane>> planes_;
  // Each var's pixels, which the display shows, and the vars over them.
  std::vector<std::vector<float>> pixels_;
  std::vector<render::RenderedVar> vars_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END
