// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where a film's light becomes the color of an image. A device accumulates
// light as the observer sees it, in CIE XYZ, which holds every color without
// a negative number and sums as light does; the images umbra writes and shows
// are ACEScg (include/umbra/device/colorimetry.h). The change happens here and
// nowhere else, on the host, once a film is folded and before anything reads
// it as a color: the denoiser, which is trained on RGB, the display and the
// product's file. Films cross to the coordinator, fold and are kept in a
// checkpoint as XYZ.
//
// The change is linear, so it may wait until the end: the ACEScg of a mean is
// the mean of the samples' ACEScg.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// What a film's plane of a render var holds, next to what the var shows.
enum class FilmValue : std::uint8_t {
  // The var's own channels, as they are.
  kAsShown,
  // CIE XYZ, then an alpha, of a var that shows ACEScg, then the alpha.
  kXyz,
};

// Writes to `shown` what a var shows of `plane`, its plane of a film, which
// holds `value`: a copy, or its light in ACEScg beside its alpha. Both have
// the same size, of whole pixels: four floats each for kXyz.
void ShowPlane(FilmValue value, std::span<const float> plane,
               std::span<float> shown);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END
