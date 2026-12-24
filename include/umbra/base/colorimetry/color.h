// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A color as umbra stores it in render data, the copy of a scene that a device
// renders from: a red, a green and a blue, with or without an alpha.
//
// The three numbers say how much to mix of three fixed lights, the primaries
// of ACEScg (include/umbra/base/colorimetry/colorimetry.h). They are linear:
// twice the number is twice the light
// (include/umbra/base/bridge/ocio/ocio.h).
//
// The same three numbers may say how much light a lamp gives, or what share of
// the light a surface sends back. The color does not say which. The field that
// holds it does. include/umbra/contract/prim/render_data.h gives the units and
// conventions of render data.

#pragma once

#include <array>
#include <tuple>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::colorimetry {

// A color in ACEScg, the reference color space: the one that umbra holds every
// color of a scene in. The color carries no spectral kind, which says how it
// becomes a spectrum: as light, as a share of light, or as an unbounded
// number. The code that reads the color knows its kind
// (docs/adr/0007-spectral-rendering-from-acescg.md,
// include/umbra/render/backend/spectrum/uplift.h).
struct Color {
  // The linear red, green and blue, on ACEScg's primaries, AP1. They have no
  // bounds: a bright light is above 1, and a color outside the primaries'
  // triangle has a negative number.
  std::array<float, 3> rgb{};
};

// The members of a color, in order (see include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Color& color) {
  const auto& [rgb] = color;
  return std::tie(rgb);
}

// A color with an alpha, which says how much the color covers what lies behind
// it. A change of color space converts the color, and leaves the alpha as it
// is.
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
