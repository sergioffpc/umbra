// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Where the light in a film becomes the color of an image. A film is the memory
// that holds an image while it renders
// (include/umbra/contract/film/film_layout.h). This file owns when its numbers
// turn from CIE XYZ into ACEScg, and why they turn so late.
//
// The problem. A color can be written as three numbers in more than one way.
// CIE XYZ and ACEScg are two of them
// (include/umbra/base/colorimetry/colorimetry.h). umbra needs both:
//
// - A film gathers XYZ. A ray of light carries wavelengths, and the standard
//   observer, an average eye, turns them into X, Y and Z
//   (include/umbra/render/backend/spectrum/observer.h).
// - The image files hold ACEScg, an amount of red, of green and of blue
//   (docs/adr/0007-spectral-rendering-from-acescg.md). The denoiser too works
//   on red, green and blue (include/umbra/coordinator/image/denoiser.h).
//
// So somewhere between the two, every pixel has to change from one to the
// other.
//
// The solution. The change comes at one place, ShowPlane, and as late as
// possible. Everything before it holds XYZ, and everything after it ACEScg:
//
//   CIE XYZ                              │  ACEScg
//                                        │
//   films of the ──▶ product film ── ShowPlane ─┬─▶ denoiser ─▶ image file
//   render nodes          │              │      ├─▶ image file
//                         ▼              │      └─▶ display
//                     checkpoint         │
//
// The coordinator node, the process that directs the render, adds up the films
// that the render nodes send. The product film holds the result, and the
// coordinator node calls ShowPlane on it. The product film itself stays XYZ, as
// does the checkpoint, the file from which a stopped run goes on.
//
// Why it may wait. The change multiplies X, Y and Z by fixed numbers and adds
// them up. Such a change is linear: it does not matter whether the samples are
// averaged first or changed first. For example, a pixel has two samples. One is
// black, and the other has X = 0.307, Y = 0.249 and Z = 0.100, which is
// (0.4, 0.2, 0.1) in ACEScg.
//
// - Averaged first, X, Y and Z are half as large. They change to
//   (0.2, 0.1, 0.05).
// - Changed first, the average of (0, 0, 0) and (0.4, 0.2, 0.1) is
//   (0.2, 0.1, 0.05) too.
//
// So one change per pixel does, however many samples the pixel has.
//
// Not every plane holds light. A plane is the part of a film that holds one
// render var, one quantity per pixel such as the color or the depth. A depth in
// meters is no color, and must not change. FilmValue says which kind a plane is
// (include/umbra/contract/product/film_value.h), and ShowPlane goes by it.

#pragma once

#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/contract/product/film_value.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::image {

// Writes to `shown` the pixels that a var shows, from `plane`, the var's plane
// of a film. `value` says what the plane holds:
// - kAsShown: `shown` becomes a copy of `plane`;
// - kXyz: each pixel is four floats, X, Y, Z and the alpha. `shown` gets the
//   same light in ACEScg, and the same alpha.
//
// `plane` and `shown` have the same size, in whole pixels. A red, a green or a
// blue comes out negative when the color lies outside ACEScg's triangle, and
// ShowPlane keeps it so.
void ShowPlane(contract::product::FilmValue value, std::span<const float> plane,
               std::span<float> shown);

}  // namespace umbra::coordinator::image

UMBRA_ASSUME_NONNULL_END
