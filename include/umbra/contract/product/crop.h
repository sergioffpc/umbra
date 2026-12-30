// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The crop: a rectangle of pixels that one run renders, chosen with `umbra
// render --crop`. This file owns the crop
// (docs/adr/0098-a-crop-renders-a-rectangle-of-the-image-for-one-run.md).
//
// The problem. Someone who adjusts one detail, such as the reflection in an
// eye, waits for the whole image at each try. The scene can ask for a part of
// the image already, with dataWindowNDC
// (include/umbra/contract/product/image.h). But that takes an edit of the
// stage for each try, and the edit has to be undone before the final render.
//
// The solution. The crop is given on the command line, for one run alone, and
// in pixels, as an image viewer shows them. It is written as oiiotool writes
// one: the width and the height, then the left and the top pixel, counted from
// the top left of the image:
//
//   256x256+812+440
//
//   x = 812 ──▶┌──────── 256 ────────┐
//              │                     │ ◀── y = 440
//             256      the crop      │
//              │                     │
//              └─────────────────────┘
//
// An offset may be negative, as in 256x256-16-16, to reach the pixels that a
// product renders beyond the left or the top edge of the image, its overscan.
//
// The crop counts in the pixels of the render settings' resolution. The
// products of a run may have other resolutions, so the crop becomes a window
// in NDC, the fractions of the image that dataWindowNDC holds too. A product of
// another resolution then renders the same part of the image, with its own
// pixels. From a crop of w × h pixels at (x, y), in an image of R_w × R_h
// pixels, the window runs, in NDC:
//
//   from u = x / R_w            to u = (x + w) / R_w
//   from v = 1 − (y + h) / R_h  to v = 1 − y / R_h
//
// v counts up from the bottom of the image, and y down from its top, so y is
// flipped. On an image of 8 × 4 pixels, the crop 4x2+0+0 is its top left
// quarter: u from 0 to 0.5, and v from 0.5 to 1.
//
// A product renders the part of the image that its own data window and the crop
// both cover. So a crop never renders a pixel that the full render does not
// have. Each pixel keeps its coordinates whatever the window, and so takes the
// samples it takes in the full render.

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// A rectangle of the image, in pixels of the render settings' resolution.
struct Crop {
  // The width and the height in pixels, each at least 1.
  std::array<std::int32_t, 2> size{1, 1};
  // The left column and the top row, counted from the top left of the image.
  // Either may be negative.
  std::array<std::int32_t, 2> offset{0, 0};

  friend bool operator==(const Crop&, const Crop&) = default;
};

// The crop that `text` writes, as WxH+X+Y, such as "256x256+812+440". Each
// offset takes its own sign, + or -. Fails with kInvalidArgument when the text
// has another form, and when the width or the height is below 1.
[[nodiscard]] std::expected<Crop, base::core::Error> ParseCrop(
    std::string_view text);

// The text that ParseCrop reads back to `crop`, such as "256x256+812+440" or
// "16x8-16-4".
[[nodiscard]] std::string CropText(const Crop& crop);

// The window of `crop`, as xmin, ymin, xmax, ymax in NDC, for an image of
// `resolution` pixels. The window holds the centers of the crop's pixels and of
// no other.
[[nodiscard]] std::array<float, 4> CropWindowNdc(
    const Crop& crop, const std::array<std::int32_t, 2>& resolution);

// The part that the windows `one` and `other` both cover, as xmin, ymin, xmax,
// ymax in NDC. When they do not meet, its max lies below its min, and it holds
// no pixel.
[[nodiscard]] std::array<float, 4> IntersectWindows(
    const std::array<float, 4>& one, const std::array<float, 4>& other);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
