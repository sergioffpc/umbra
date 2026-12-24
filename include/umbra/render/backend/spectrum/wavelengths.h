// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The four wavelengths that a path carries its light at, and how they are drawn
// (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md). This file owns
// the visible range and the hero wavelength. The code is single-source, and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// The problem. Light is a wave, and its wavelength is the distance from one
// crest of the wave to the next. It is measured in nanometers (nm), millionths
// of a millimeter. Light of 450 nm is blue, and light of 650 nm is red. What a
// lamp sends out and what a surface sends back differ from one wavelength to
// the next. So to know the color of a pixel, umbra would have to follow the
// light of every wavelength there is, and add up what an eye sees of each
// (include/umbra/render/backend/spectrum/observer.h). There are infinitely many
// of them.
//
// The solution. umbra draws a few wavelengths at random, as it does for
// everything else that it cannot add up whole
// (include/umbra/render/backend/sampler/sampler.h). A path is one way that
// light may take from a lamp to the camera. Each path draws wavelengths of its
// own, and follows its light at those alone. One path tells little. A pixel
// averages many paths, and together they cover all wavelengths.
//
// The visible range. The wavelengths are drawn from 360 to 830 nm, a range of
// 470 nm. The CIE, the international body for light and color, tabulates how an
// eye responds over this range. umbra takes the response outside it as zero, so
// light out there adds nothing to a pixel, and no path looks for it.
//
// The density. Every wavelength of the range is as likely to be drawn as any
// other. The draw is spread evenly over 470 nm, so 1/470 of it falls on each
// nanometer. That is its density
// (include/umbra/render/backend/density/density.h). Whoever reads the light of
// a drawn wavelength divides it by the density. To divide by 1/470 is to
// multiply by 470: the one wavelength that was drawn stands for all
// 470 nanometers.
//
// Four at once. With one wavelength per path, a pixel shows colored noise. A
// path at 450 nm sees only blue, and says nothing of the red. A pixel of a gray
// wall then holds a few strong colors that happened to be drawn, and it takes
// many paths until they balance into gray. So each path carries four
// wavelengths.
//
// They are not four separate draws, because four draws may fall close together,
// and leave the rest of the range unseen. Instead, the path draws one, the hero
// wavelength. The other three follow it at equal steps of a quarter of the
// range, 117.5 nm. A step that passes the end of the range goes on from its
// start. Here is a hero of 440 nm, and below it a hero of 700 nm, with the hero
// as ● and the three others as ○:
//
//   360 nm    477.5       595        712.5     830 nm
//   ┼───────●───┼──────○───┼───────○───┼──────○───┼
//           440        557.5       675        792.5
//
//   ┼─────────○─┼─────────○┼─────────●─┼─────────○┼
//            465       582.5        700       817.5
//
// In the second one, 700 + 117.5 = 817.5 nm. The next step gives 935 nm, which
// is 105 nm past the end, and so becomes 360 + 105 = 465 nm. The last is
// 582.5 nm.
//
// Wherever the hero falls, each quarter of the range holds one of the four. So
// every path sees light from all over the range.
//
// Each of the four is a fair draw. The hero falls evenly over the range. Moving
// every possible hero by the same step, and wrapping what passes the end, gives
// wavelengths that fall evenly too. So all four have the density 1/470 per
// nanometer. The average of what the four say is therefore as right as what one
// says, and far less noisy.
//
// The name of the hero comes from what it does later. Where the light bounces,
// one wavelength has to choose the direction for all four, and the hero does.
// include/umbra/render/backend/density/spectral_density.h explains what that
// asks of the other three.
//
// The formulas. R is the width of the range, 470 nm, and u is a random number
// from 0 up to 1, spread evenly:
//
//   λ₀ = 360 nm + R u
//   λₖ = 360 nm + ((λ₀ − 360 nm + k R/4) mod R),   k = 1, 2, 3
//
// Here "mod R" takes away R when the number reaches R.
//
// Source:
// - Alexander Wilkie, Sehera Nawaz, Marc Droske, Andrea Weidlich and Johannes
//   Hanika, "Hero Wavelength Spectral Sampling", Computer Graphics Forum 33(4)
//   (Eurographics Symposium on Rendering), 2014, doi:10.1111/cgf.12419; the
//   hero and its rotated wavelengths.

#pragma once

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// The ends of the visible range.
inline constexpr base::quantity::Nanometers<float> kShortestWavelength(360.0F);
// See kShortestWavelength.
inline constexpr base::quantity::Nanometers<float> kLongestWavelength(830.0F);
// The width R of the visible range.
inline constexpr base::quantity::Nanometers<float> kVisibleRange =
    kLongestWavelength - kShortestWavelength;

// The wavelengths of one path, the hero first, and the density that drew each,
// per nanometer. Every wavelength lies within the visible range.
struct PathWavelengths {
  std::array<base::quantity::Nanometers<float>, density::kPathWavelengths>
      lanes;
  std::array<density::WavelengthDensity, density::kPathWavelengths> densities;
};

namespace wavelengths_internal {

// `wavelength`, moved back by the width of the range when it passes the end. It
// lies less than two widths above the start of the range. The result is in
// [kShortestWavelength, kLongestWavelength).
UMBRA_HOST_DEVICE [[nodiscard]] constexpr base::quantity::Nanometers<float>
Wrapped(base::quantity::Nanometers<float> wavelength) UMBRA_NONBLOCKING {
  return wavelength < kLongestWavelength ? wavelength
                                         : wavelength - kVisibleRange;
}

}  // namespace wavelengths_internal

// The wavelengths of a path, drawn from `uniform` in [0, 1]. The hero lies at
// that fraction of the visible range: 0.5 gives 595 nm. The other three follow
// the hero, a quarter of the range apart. A sampler gives numbers below 1, but
// rounding may turn one into 1, which wraps to the start of the range.
UMBRA_HOST_DEVICE [[nodiscard]] constexpr PathWavelengths SampleWavelengths(
    float uniform) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(base::math::IsWithinUnit(uniform),
                "the sampler's uniforms lie in [0, 1)");
  using wavelengths_internal::Wrapped;
  static_assert(density::kPathWavelengths == 4);
  const base::quantity::Nanometers<float> quarter = kVisibleRange / 4.0F;
  const base::quantity::Nanometers<float> hero =
      Wrapped(kShortestWavelength + (kVisibleRange * uniform));
  const base::quantity::Nanometers<float> second = Wrapped(hero + quarter);
  const base::quantity::Nanometers<float> third = Wrapped(second + quarter);
  const base::quantity::Nanometers<float> fourth = Wrapped(third + quarter);
  // Every nanometer of the range is equally likely, so the density is 1/R.
  const density::WavelengthDensity density(1.0F / kVisibleRange.Value());
  return {
      .lanes = {hero, second, third, fourth},
      .densities = {density, density, density, density},
  };
}

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
