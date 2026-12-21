// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a render var's plane of a film holds. A film holds light in CIE XYZ,
// and the var of that light shows ACEScg. Every other plane holds its var's
// own channels. FilmValue names the two cases.
//
// A render var's row says which case its plane is
// (include/umbra/contract/product/render_vars.h). A checkpoint records the case
// of each var it keeps (include/umbra/coordinator/checkpoint/checkpoint.h).
//
// include/umbra/coordinator/image/film_color.h owns the theory: why a film
// holds XYZ, and where XYZ becomes ACEScg.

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
