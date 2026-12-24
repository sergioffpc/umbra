// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the numbers of a film mean. A film is the memory that holds an image as
// it renders. It has one plane, a block of numbers, for each render var, each
// quantity that the image holds (include/umbra/contract/film/film_layout.h).
//
// The problem. A render var of light shows ACEScg, a red, a green and a blue.
// But a film gathers light in CIE XYZ, three other numbers for the same color
// (include/umbra/base/colorimetry/colorimetry.h). The depth has no color, and a
// film holds it as it is. All planes are plain floats, so nothing in them says
// which is which. Someone who shows XYZ as if it were red, green and blue gets
// wrong colors.
//
// The solution. FilmValue names the two cases. Each render var's row in the
// table says which one its plane is
// (include/umbra/contract/product/render_vars.h). A checkpoint, the file that a
// stopped render goes on from, records it for each var it keeps
// (include/umbra/coordinator/checkpoint/checkpoint.h).
//
// include/umbra/coordinator/image/film_color.h says why a film holds XYZ, and
// where XYZ becomes ACEScg.

#pragma once

#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// What a render var's plane of a film holds, compared with what the var
// shows.
enum class FilmValue : std::uint8_t {
  // The var's own channels, as they are.
  kAsShown,
  // CIE XYZ and an alpha, four floats per pixel. The var shows ACEScg and
  // the same alpha.
  kXyz,
};

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
