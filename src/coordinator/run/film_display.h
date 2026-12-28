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
//
// The small image of a learning phase. A guided frame starts with a learning
// phase, which traces a small image through each camera
// (include/umbra/contract/pass/learning.h). Its color shows the whole frame
// before the first partial film comes. So a product frame of that camera
// shows it, enlarged, in each pixel that holds no sample yet: the pixel of
// the small image at the same place of the image, in the color vars. Each
// partial film replaces it where it has samples. Once every pixel has some,
// the small image is gone from the display:
//
//   small image (2 × 1)      product (8 × 4), after a partial film of the
//   ┌───┬───┐                left half
//   │ a │ b │                ┌───────┬───────┐
//   └───┴───┘                │ film  │ b b b │
//                            │ film  │ b b b │
//                            └───────┴───────┘
//
// The small image goes nowhere else: not into the product film, so neither
// into a checkpoint nor into a file. A product of another size than the one
// traced, through the same camera, shows it stretched over its own
// resolution.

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

// The small image of a learning phase, as the display enlarges it (see the
// file's description).
struct SmallImage {
  // Its resolution and its data window (contract::pass::LearningImage).
  contract::product::Image image;
  // contract::pass::kSmallImageChannels floats for each pixel of its data
  // window, row by row: X, Y, Z and the alpha.
  std::vector<float> pixels;
};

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

  // Shows `small`, a small image of the product's camera, in the pixels that
  // hold no sample, from the next Show on. It replaces the small image
  // before, if any. `small`'s pixels cover its data window.
  void Preview(const SmallImage& small);

  // Whether a small image shows in some pixel.
  [[nodiscard]] bool HasSmallImage() const { return small_.has_value(); }

  // Copies `film`, the current buffer of the product film, into the display's
  // pixels, or nothing when `film` is empty, before any pass has folded.
  // Shows the small image in the color vars where the film's count plane
  // holds no sample, or everywhere for an empty `film`, and forgets it when
  // every pixel has samples. Then the display shows the whole data window.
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
  // The small image, ready to show: each of its pixels in ACEScg and alpha,
  // and the pixel of it that each column and each row of the product's data
  // window shows, as an index into its data window.
  struct Shown {
    std::vector<float> pixels;
    std::vector<std::size_t> columns;
    std::vector<std::size_t> rows;
    std::size_t width = 0;
  };

  // Writes `small`, the small image, into each color var's pixels that hold
  // no sample in `film`: those whose count is 0, or all of them when `film`
  // is empty. Forgets the small image once every pixel holds a sample.
  void ShowSmallImage(const Shown& small, std::span<const float> film);
  // Writes `small` into the pixels of `var`, a color var's pixels, whose
  // count in `counts` is 0, or into all of them when `counts` is empty.
  static void ShowSmallImageIn(const Shown& small,
                               std::span<const float> counts,
                               std::span<float> var);
  // Whether every pixel holds a sample: `counts`, the count plane, is not
  // empty and holds no 0.
  [[nodiscard]] static bool IsCovered(std::span<const float> counts);

  // Each render var's pixels, which the display shows.
  std::vector<std::vector<float>> pixels_;
  // The small image, while some pixel shows it.
  std::optional<Shown> small_;
  // The render vars as the display sees them, over pixels_.
  std::vector<contract::product::RenderedVar> vars_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
