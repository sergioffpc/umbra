// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// CIE XYZ, the space the film holds light in, and how XYZ becomes ACEScg.
// umbra reads colors and writes images in ACEScg
// (docs/adr/0007-spectral-rendering-from-acescg.md). This file owns what a
// color's numbers mean.
//
// A color is three numbers because an eye has three kinds of cones. Two
// mixtures of wavelengths that excite the three cones alike look the same,
// however different their spectra. The CIE's 1931 standard observer records
// which mixtures match. It is three response curves, x̄(λ), ȳ(λ) and z̄(λ).
// A spectrum's X, Y and Z are its integrals against them
// (include/umbra/render/backend/spectrum/observer.h). Y is the luminance: how
// bright the color looks. Every color an eye sees has X, Y and Z that are not
// negative. That is why the film holds XYZ: no light is lost to a gamut.
//
// Chromaticity. The chromaticity tells a color apart from its brightness,
// as a point of a plane. It divides X and Y by the sum of all three:
//
//   x = X / (X + Y + Z),   y = Y / (X + Y + Z)
//
// For example, ACEScg's white has x = 0.32168 and y = 0.33767. Four such
// points define an RGB space:
// - its primaries, the colors of (1, 0, 0), (0, 1, 0) and (0, 0, 1);
// - its white, the color of (1, 1, 1), whose luminance is 1.
// They fix one matrix from RGB to XYZ. The matrix's columns are the
// primaries' XYZ, scaled so that their sum is the white's XYZ. The inverse
// matrix goes back. ACEScg's primaries are the ones ACES names AP1. Its
// white lies close to daylight of 6000 K.
//
// A color that XYZ holds may lie outside the triangle of AP1's primaries.
// One of its ACEScg numbers is then negative. The negative number is kept,
// since an image's pixels and a compositor's arithmetic are unbounded.
//
// No adaptation to another white happens between XYZ and ACEScg. The
// film's XYZ are of light whose white is ACEScg's own.
// include/umbra/render/backend/spectrum/observer.h makes it so.
//
// Sources:
// - Commission Internationale de l'Éclairage, "Colorimetry", CIE 015:2018,
//   4th edition, doi:10.25039/TR.015.2018; XYZ and chromaticities.
// - Academy of Motion Picture Arts and Sciences, "ACEScg: A Working Space for
//   CGI Render and Compositing", S-2014-004, 2014; the primaries, the white
//   and the matrices.

#pragma once

#include <array>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::colorimetry {

// Light as the CIE 1931 2° observer sees it: X, Y and Z. They are scaled
// so that ACEScg's white, (1, 1, 1), has a luminance Y of 1.
struct Xyz {
  // X, Y and Z, in order.
  std::array<float, 3> xyz{};
};

// The chromaticities x and y of ACEScg's red, green and blue primaries and
// of its white, in that order. An OpenEXR file's `chromaticities` lists
// them in the same order.
inline constexpr std::array<float, 8> kAcescgChromaticities = {
    0.713F, 0.293F, 0.165F, 0.830F, 0.128F, 0.044F, 0.32168F, 0.33767F,
};

// The XYZ of ACEScg's white, with a luminance Y of 1.
inline constexpr Xyz kAcescgWhite{
    .xyz = {0.32168F / 0.33767F, 1.0F, (1.0F - 0.32168F - 0.33767F) / 0.33767F},
};

namespace colorimetry_internal {

// The dot product of `row` and `column`: one number of a matrix's product
// with a color.
[[nodiscard]] constexpr float Product(const std::array<float, 3>& row,
                                      const std::array<float, 3>& column) {
  return (std::get<0>(row) * std::get<0>(column)) +
         (std::get<1>(row) * std::get<1>(column)) +
         (std::get<2>(row) * std::get<2>(column));
}

}  // namespace colorimetry_internal

// `color`, in ACEScg, as XYZ.
[[nodiscard]] constexpr Xyz ToXyz(const Color& color) {
  using colorimetry_internal::Product;
  return {
      .xyz =
          {
              Product({0.6624541811F, 0.1340042065F, 0.1561876870F}, color.rgb),
              Product({0.2722287168F, 0.6740817658F, 0.0536895174F}, color.rgb),
              Product({-0.0055746495F, 0.0040607335F, 1.0103391003F},
                      color.rgb),
          },
  };
}

// `light` in ACEScg. The inverse of ToXyz. A channel is negative where
// the color lies outside AP1's triangle.
[[nodiscard]] constexpr Color ToAcescg(const Xyz& light) {
  using colorimetry_internal::Product;
  return {
      .rgb =
          {
              Product({1.6410233797F, -0.3248032942F, -0.2364246952F},
                      light.xyz),
              Product({-0.6636628587F, 1.6153315917F, 0.0167563477F},
                      light.xyz),
              Product({0.0117218943F, -0.0082844420F, 0.9883948585F},
                      light.xyz),
          },
  };
}

}  // namespace umbra::base::colorimetry

UMBRA_ASSUME_NONNULL_END
