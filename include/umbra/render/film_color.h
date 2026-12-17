// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The one place where a film's light becomes the color of an image. A device
// accumulates light in CIE XYZ, the color space of the standard observer.
// XYZ holds every color without a negative number, and it sums as light
// does. The images that umbra writes and shows are ACEScg (see
// include/umbra/device/colorimetry.h).
//
// The change to ACEScg happens on the host, once a film is folded. It comes
// before anything reads the film as a color:
// - the denoiser, which is trained on RGB;
// - the display;
// - the product's file.
//
// Films cross to the coordinator as XYZ, fold as XYZ, and are kept in a
// checkpoint as XYZ.
//
// The change is linear, so it can wait until the end. The ACEScg of a mean
// is the mean of the samples' ACEScg.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// What a render var's plane of a film holds, compared with what the var
// shows.
enum class FilmValue : std::uint8_t {
  // The var's own channels, as they are.
  kAsShown,
  // CIE XYZ and an alpha, four floats a pixel. The var shows ACEScg and
  // the same alpha.
  kXyz,
};

// Writes to `shown` what a var shows of `plane`, the var's plane of a film.
// `value` says what the plane holds. kAsShown gives a copy. kXyz gives each
// pixel's light in ACEScg, beside its alpha. `plane` and `shown` have the
// same size, in whole pixels. A pixel of kXyz is four floats.
void ShowPlane(FilmValue value, std::span<const float> plane,
               std::span<float> shown);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
