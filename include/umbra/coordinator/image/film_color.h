// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The one place where a film's light becomes the color of an image. A device
// accumulates light in CIE XYZ, the color space of the standard observer.
// XYZ holds every color without a negative number, and it sums as light
// does. The images that umbra writes and shows are ACEScg (see
// include/umbra/base/colorimetry/colorimetry.h).
//
// The change to ACEScg happens on the host, once a film is folded. It comes
// before anything reads the film as a color:
// - the denoiser, which is trained on RGB;
// - the display;
// - the product's file.
//
// Films cross to the coordinator node as XYZ, fold as XYZ, and are kept in a
// checkpoint as XYZ.
//
// The change is linear, so it can wait until the end. The ACEScg of a mean
// is the mean of the samples' ACEScg.
//
// FilmValue says which planes of a film hold XYZ
// (include/umbra/contract/product/film_value.h). ShowPlane makes the change.

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/contract/product/film_value.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Writes to `shown` what a var shows of `plane`, the var's plane of a film.
// `value` says what the plane holds. kAsShown gives a copy. kXyz gives each
// pixel's light in ACEScg, beside its alpha. `plane` and `shown` have the
// same size, in whole pixels. A pixel of kXyz is four floats.
void ShowPlane(contract::product::FilmValue value, std::span<const float> plane,
               std::span<float> shown);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
