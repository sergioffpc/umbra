// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A color as render data carries it: linear RGB in ACEScg, with or without
// an alpha.
//
// Read it in the units and conventions of render data. See
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <array>
#include <tuple>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::colorimetry {

// A color in ACEScg, the reference color space. It has no spectral kind.
// The code that reads it gives it one
// (docs/adr/0007-spectral-rendering-from-acescg.md).
struct Color {
  // The linear red, green and blue on ACEScg's AP1 primaries, unbounded.
  std::array<float, 3> rgb{};
};

// The members of a color, in order (see include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Color& color) {
  const auto& [rgb] = color;
  return std::tie(rgb);
}

// A color with an alpha. The alpha is not converted with the color.
struct ColorAlpha {
  // The linear red, green and blue, in ACEScg.
  std::array<float, 3> rgb{};
  // The coverage, from 0, transparent, to 1, opaque.
  float alpha = 1.0F;
};

// The members of a color with an alpha, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const ColorAlpha& color) {
  const auto& [rgb, alpha] = color;
  return std::tie(rgb, alpha);
}

}  // namespace umbra::base::colorimetry

UMBRA_ASSUME_NONNULL_END
