// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// CIE XYZ, the space the film holds light in, and how it becomes ACEScg, the
// space umbra reads colors in and writes images in
// (docs/adr/0007-spectral-rendering-from-acescg.md). This file owns what a
// color's numbers mean.
//
// A color is three numbers because an eye has three kinds of cones: two
// mixtures of wavelengths that excite the three alike look the same, however
// different their spectra. In 1931 the CIE measured which mixtures match,
// and tabulated three response curves, x̄(λ), ȳ(λ) and z̄(λ), the standard
// observer; a spectrum's X, Y and Z are its integrals against them
// (include/umbra/spectrum/observer.h). Y is its luminance, how bright it
// looks. Every color an eye sees has X, Y and Z that are not negative, which
// is why the film holds them: no light is lost to a gamut.
//
// Chromaticity. Divided by their sum, x = X/(X+Y+Z) and y = Y/(X+Y+Z) tell
// the color apart from its brightness, as a point of a plane. An RGB space is
// given by four such points: its primaries, the colors of (1, 0, 0),
// (0, 1, 0) and (0, 0, 1), and its white, the color of (1, 1, 1), whose
// luminance is 1. They fix one matrix from RGB to XYZ, whose columns are the
// primaries' XYZ, scaled so that their sum is the white's; its inverse goes
// back. ACEScg's primaries are those ACES names AP1, and its white lies close
// to daylight of 6000 K.
//
// A color that XYZ holds may lie outside the triangle of AP1's primaries:
// one of its ACEScg numbers is then negative. It is kept, as an image's
// pixels and a compositor's arithmetic are unbounded.
//
// No adaptation to another white happens between the two: the film's XYZ are
// of light whose white is ACEScg's own, as include/umbra/spectrum/observer.h
// makes it.
//
// Sources:
// - Commission Internationale de l'Éclairage, "Colorimetry", CIE 015:2018,
//   4th edition, doi:10.25039/TR.015.2018; XYZ and chromaticities.
// - Academy of Motion Picture Arts and Sciences, "ACEScg: A Working Space for
//   CGI Render and Compositing", S-2014-004, 2014; the primaries, the white
//   and the matrices.

#pragma once

#include <array>

#include "umbra/core/safety.h"
#include "umbra/device/color.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// Light as the CIE 1931 2° observer sees it: X, Y and Z, scaled so that
// ACEScg's white, (1, 1, 1), has a luminance Y of 1.
struct Xyz {
  // X, Y and Z, in order.
  std::array<float, 3> xyz{};
};

// The chromaticities x and y of ACEScg's red, green and blue primaries and of
// its white, in that order: as an OpenEXR file's `chromaticities` lists them.
inline constexpr std::array<float, 8> kAcescgChromaticities = {
    0.713F, 0.293F, 0.165F, 0.830F, 0.128F, 0.044F, 0.32168F, 0.33767F,
};

// XYZ of ACEScg's white.
inline constexpr Xyz kAcescgWhite{
    .xyz = {0.32168F / 0.33767F, 1.0F, (1.0F - 0.32168F - 0.33767F) / 0.33767F},
};

namespace colorimetry_internal {

// `row` times `column`: one number of a matrix's product with a color.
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

// `light` in ACEScg, a channel negative where AP1's triangle does not hold
// its color. The inverse of ToXyz.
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

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
