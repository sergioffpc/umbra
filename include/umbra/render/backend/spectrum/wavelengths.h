// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The four wavelengths that a path carries its light at, and how they are
// drawn (docs/adr/0050-paths-carry-four-wavelengths-led-by-a-hero.md). The
// code is single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Light is a mixture of wavelengths. What a surface or a lamp does to light
// depends on the wavelength λ. So a pixel's color is an integral over λ. The
// integrand is the light that reaches the pixel, times the response of an eye
// (include/umbra/render/backend/spectrum/observer.h). A path tracer estimates
// this integral as it estimates every other one
// (include/umbra/render/backend/sampler/sampler.h). It draws wavelengths. It
// divides what each wavelength carries by the density that drew it.
//
// The visible range. Wavelengths run from 360 to 830 nm. The CIE tabulates
// its observer over this range. umbra takes the response outside the range as
// zero, so light there adds nothing to a pixel.
//
// Four at once. With one wavelength per path, a pixel's color stays noisy
// long after its brightness settles. A path at 450 nm says nothing of the red.
// So a path carries four wavelengths. The hero wavelength is drawn uniformly
// over the range, of width R = 470 nm:
//
//   λ₀ = 360 nm + R u,   u uniform in [0, 1)
//
// The other three follow the hero, a quarter of the range apart. They wrap
// past the end of the range:
//
//   λₖ = 360 nm + ((λ₀ − 360 nm + k R/4) mod R),   k = 1, 2, 3
//
// Four points a quarter of the range apart always cover the range, whatever
// u. Each quarter holds one point. So a path's color is far less noisy than
// with four independent wavelengths. Each λₖ is the hero shifted by a
// constant and wrapped. So each λₖ is uniform too, of density 1/R per
// nanometer. Each λₖ alone is a fair sample of the integral, and so is the
// mean of the four.
//
// Source:
// - Alexander Wilkie, Sehera Nawaz, Marc Droske, Andrea Weidlich and
//   Johannes Hanika, "Hero Wavelength Spectral Sampling", Computer Graphics
//   Forum 33(4) (Eurographics Symposium on Rendering), 2014,
//   doi:10.1111/cgf.12419; the hero and its rotated wavelengths.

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

// The wavelengths of one path, the hero first, and the density that drew
// each. Every wavelength lies within the visible range.
struct PathWavelengths {
  std::array<base::quantity::Nanometers<float>, density::kPathWavelengths>
      lanes;
  std::array<density::WavelengthDensity, density::kPathWavelengths> densities;
};

namespace wavelengths_internal {

// `wavelength`, less than twice the range above its start, wrapped into
// [kShortestWavelength, kLongestWavelength).
UMBRA_HOST_DEVICE [[nodiscard]] constexpr base::quantity::Nanometers<float>
Wrapped(base::quantity::Nanometers<float> wavelength) UMBRA_NONBLOCKING {
  return wavelength < kLongestWavelength ? wavelength
                                         : wavelength - kVisibleRange;
}

}  // namespace wavelengths_internal

// The wavelengths of a path, drawn from `uniform` in [0, 1]. The hero lies at
// that fraction of the visible range. The rounding of a uniform may reach 1,
// which wraps to the start of the range. The other three follow the hero, a
// quarter of the range apart.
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
  // Each wavelength is uniform, of density 1/R per nanometer.
  const density::WavelengthDensity density(1.0F / kVisibleRange.Value());
  return {
      .lanes = {hero, second, third, fourth},
      .densities = {density, density, density, density},
  };
}

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
