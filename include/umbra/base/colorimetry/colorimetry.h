// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A color as three numbers: the two ways umbra writes them, CIE XYZ and ACEScg,
// and the step from one to the other. This file owns what the three numbers of
// CIE XYZ mean, and what a chromaticity is.
//
// Why three numbers. Light is a mixture of wavelengths, and a wavelength on
// its own has a color: 450 nm is blue, 650 nm is red. To describe a light
// exactly, one would have to say how much of every wavelength it holds. That
// is its spectrum (include/umbra/render/backend/spectrum/sampled_spectrum.h).
//
// An eye sees far less than that. It has three kinds of color-sensitive cells,
// the cones, and each kind answers to the whole mixture with one signal. Two
// lights that give the three kinds the same signals look the same, however
// different their spectra. So three numbers are enough to say what color a
// light has.
//
// CIE XYZ. Eyes differ, so everyone has to agree on one. The CIE, the
// international body for light and color, defines an average eye: the 1931
// standard observer. It turns any spectrum into three numbers, X, Y and Z. Two
// lights look the same to that eye when their X, Y and Z are the same.
// include/umbra/render/backend/spectrum/observer.h explains how a spectrum
// becomes the three.
//
// X, Y and Z are not the signals of the cones themselves. The CIE chose three
// numbers that say the same, and are easier to work with:
//
// - Y alone is the luminance: how bright the light looks.
// - X and Z hold the rest of what sets the color.
// - None of the three is ever negative, for any light that an eye can see.
//
// The three also add up as light does. The X of two lights together is the X
// of one plus the X of the other, and so for Y and Z.
//
// umbra gathers the light of an image in XYZ, in the film: the memory that
// holds the image while it renders. XYZ has a place for every color, so the
// film loses none.
//
// Chromaticity. Take a light, and then twice as much of the same light. X, Y
// and Z all double. The color is the same, only brighter. A chromaticity is
// what stays: the color without its brightness. It divides X, and Y, by the sum
// of the three, so that a doubling cancels out:
//
//   x = X / (X + Y + Z),   y = Y / (X + Y + Z)
//
// For example, a light with X = 0.307, Y = 0.249 and Z = 0.100 has x = 0.47 and
// y = 0.38, a shade of orange. Twice as much of that light has the same x and
// y.
//
// Two numbers make a point of a plane, so every color has a place on a map.
// Mix two lights, and the mixture lies on the straight line between their two
// points. Mix three, and it lies inside the triangle between their three.
//
// RGB. An RGB color says how much to mix of three such lights: a red, a green
// and a blue. They are the primaries. This is the map of ACEScg, the RGB that
// umbra converts every color of a scene to, and writes images in
// (docs/adr/0007-spectral-rendering-from-acescg.md):
//
//   y
//   ▲
//   │    P    G··                       R  red      (0.713, 0.293)
//   │         · ····                    G  green    (0.165, 0.830)
//   │         ·    ·····                B  blue     (0.128, 0.044)
//   │         ·        ····             W  white    (0.32168, 0.33767)
//   │        ··           ·····
//   │        ·                ·····
//   │        ·                    ····
//   │        ·                       ·····
//   │        ·         W                 ···R
//   │        ·                      ·········
//   │       ··             ·········
//   │       ·      ·········
//   │       B·······
//   └────────────────────────────────────────────▶ x
//
// The primaries are the ones that ACES, the film industry's color system,
// names AP1. The white is the color of equal amounts of the three, (1, 1, 1).
// It lies close to daylight of 6000 K.
// include/umbra/base/bridge/ocio/ocio.h explains what else sets one RGB apart
// from another, and why umbra works in ACEScg.
//
// From ACEScg to XYZ. The map says which red, green and blue are mixed, and
// not how bright each is. The white settles that:
//
// 1. (1, 1, 1) has to give the white, and umbra gives the white a luminance of
//    1. Only one brightness of each primary does both.
// 2. So the X, Y and Z of each primary are known.
// 3. Light adds up. The X of a color is therefore its red times the red
//    primary's X, plus its green times the green's, plus its blue times the
//    blue's. Y and Z are alike.
//
// That takes nine numbers, three for each primary. Written as three rows of
// three, they are a matrix:
//
//   X =  0.6625 R + 0.1340 G + 0.1562 B
//   Y =  0.2722 R + 0.6741 G + 0.0537 B
//   Z = −0.0056 R + 0.0041 G + 1.0103 B
//
// For example, the ACEScg color (0.4, 0.2, 0.1) is the orange above: X = 0.307,
// Y = 0.249 and Z = 0.100.
//
// From XYZ to ACEScg. The step back asks how much red, green and blue give an
// X, a Y and a Z. That is three equations with three unknowns. Their solution
// has the same shape, with nine other numbers: the inverse matrix.
//
// Colors outside the triangle. No mixture of the three primaries reaches a
// color such as P on the map. The equations still have a solution, and one of
// its numbers is negative. umbra keeps the negative number: the pixels of an
// image, and the programs that work on them, take any number. Cutting it to 0
// would change the color.
//
// One white. Color conversions often also shift every color, so that the white
// of one space becomes the white of the other. That is a chromatic adaptation
// (include/umbra/base/bridge/ocio/ocio.h). There is none here. What looks
// white in the film already has the XYZ of ACEScg's white, and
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

// Light as the CIE 1931 2° standard observer sees it: X, Y and Z. The 2° say
// that the observer looks at a small patch, 2° wide. The numbers are scaled so
// that ACEScg's white, (1, 1, 1), has a luminance Y of 1.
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

// The XYZ of ACEScg's white, with a luminance Y of 1. The chromaticity x, y
// gives it. x, y and Z's own share, 1 − x − y, add up to 1, and dividing all
// three by y makes Y 1.
inline constexpr Xyz kAcescgWhite{
    .xyz = {0.32168F / 0.33767F, 1.0F, (1.0F - 0.32168F - 0.33767F) / 0.33767F},
};

namespace colorimetry_internal {

// Multiplies each number of `row`, a row of a matrix, by the number of
// `column`, a color, in the same place, and adds up the three products. That
// is one number of the converted color.
[[nodiscard]] constexpr float Product(const std::array<float, 3>& row,
                                      const std::array<float, 3>& column) {
  return (std::get<0>(row) * std::get<0>(column)) +
         (std::get<1>(row) * std::get<1>(column)) +
         (std::get<2>(row) * std::get<2>(column));
}

}  // namespace colorimetry_internal

// `color`, in ACEScg, as XYZ. See From ACEScg to XYZ, at the top of this file.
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

// `light` in ACEScg. It undoes ToXyz. A number of the result is negative when
// the color lies outside the triangle of ACEScg's primaries.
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
