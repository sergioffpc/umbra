// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the light of a path becomes a color. This file reduces four
// wavelengths to CIE XYZ through the standard observer. It also gives the
// spectrum of the light that looks white. The code is single-source, and
// never allocates (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/base/colorimetry/colorimetry.h owns what X, Y, Z and ACEScg
// are.
//
// The reduction. The eye sees a spectrum L(λ) as three numbers. Each is the
// spectrum weighted by one response curve, over the visible range:
//
//   X = (1/k) ∫ L(λ) x̄(λ) dλ,   k = ∫ ȳ(λ) dλ
//
// Y and Z are alike. The responses x̄, ȳ and z̄ are those of the CIE 1931 2°
// standard observer. Dividing by k makes light of 1 at every wavelength have
// Y = 1. So Y keeps the unit of L. Such light has X and Z of very nearly 1
// too, since the CIE scaled its curves to the same area. This light is the
// equal-energy white.
//
// A path knows L at four wavelengths λₖ. A density p(λₖ) drew each of them.
// The mean of four estimates of the integral is an estimate too
// (include/umbra/render/backend/sampler/sampler.h):
//
//   X ≈ (1/4) Σₖ L(λₖ) x̄(λₖ) / (k p(λₖ))
//
// The film adds these samples up. A single sample is a color far from the
// right one. The mean of the samples converges to the right color.
//
// White. The equal-energy white is not ACEScg's white. A surface has no color
// in the dark. What the eye sees is the surface's reflectance times the light
// that falls on it. The RGB color authored for a surface says how it looks
// under the white of its color space. So a reflectance of 1 must reach the
// film as ACEScg's (1, 1, 1). It does when the light that falls on the
// surface has the XYZ of that white.
//
// Many spectra have that XYZ. umbra takes the one that nature shows:
// daylight. Judd, MacAdam and Wyszecki found that daylight, at any hour and
// under any sky, is very nearly a mean S₀(λ) and two corrections:
//
//   W(λ) ∝ S₀(λ) + M₁ S₁(λ) + M₂ S₂(λ)
//
// The first correction shifts toward blue or yellow. The second shifts toward
// pink or green. M₁ and M₂ give W the chromaticity of ACEScg's white. They
// are solved against these very tables, not taken from the CIE's rounded
// formula. So white is white to float's rounding. W is then scaled to a
// luminance of 1.
//
// The tables. The curves are the CIE's, every 5 nm, linear in between. So
// the integrals of their products are exact: the k above, and the solution
// for W. What a path samples converges to exactly those values.
//
// Sources:
// - Commission Internationale de l'Éclairage, "Colorimetry", CIE 015:2018,
//   4th edition, doi:10.25039/TR.015.2018; the observer and the daylight
//   components.
// - Deane B. Judd, David L. MacAdam and Günter Wyszecki, "Spectral
//   Distribution of Typical Daylight as a Function of Correlated Color
//   Temperature", Journal of the Optical Society of America 54(8), 1964,
//   doi:10.1364/JOSA.54.001031; S₀, S₁ and S₂.

#pragma once

#include <array>
#include <cstddef>
#include <iterator>

#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// The observer's response and the white at `wavelength`, from `tables`. The
// wavelength lies within the visible range. The values are linear between the
// two samples around it.
UMBRA_HOST_DEVICE [[nodiscard]] inline ObserverSample ObserverAt(
    base::quantity::Nanometers<float> wavelength,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(
      wavelength >= kShortestWavelength && wavelength <= kLongestWavelength,
      "a path's wavelengths are drawn from the visible range");
  const float position = (wavelength - kShortestWavelength) / kObserverStep;
  // The last wavelength ends the last cell, and starts none.
  constexpr std::size_t kLastCell = kObserverSamples - 2;
  const auto floor = static_cast<std::size_t>(position);
  const std::size_t cell = floor < kLastCell ? floor : kLastCell;
  const auto* const sample =
      std::next(tables.observer.begin(), static_cast<std::ptrdiff_t>(cell));
  const ObserverSample& before = *sample;
  const ObserverSample& after = *std::next(sample);
  const float fraction = position - static_cast<float>(cell);
  return {
      .x = base::math::Lerp(before.x, after.x, fraction),
      .y = base::math::Lerp(before.y, after.y, fraction),
      .z = base::math::Lerp(before.z, after.z, fraction),
      .white = base::math::Lerp(before.white, after.white, fraction),
  };
}

// The light of ACEScg's white, of luminance 1, at `wavelengths`.
UMBRA_HOST_DEVICE [[nodiscard]] inline SampledSpectrum WhiteAt(
    const PathWavelengths& wavelengths,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  const auto white = [&](base::quantity::Nanometers<float> wavelength) {
    return ObserverAt(wavelength, tables).white;
  };
  return SampledSpectrum({
      white(std::get<0>(wavelengths.lanes)),
      white(std::get<1>(wavelengths.lanes)),
      white(std::get<2>(wavelengths.lanes)),
      white(std::get<3>(wavelengths.lanes)),
  });
}

// What the observer sees of `radiance`, a path's light at its
// `wavelengths`. The radiance is finite and not negative. The result is one
// sample of the light's X, Y and Z. Its mean over paths is the light's X, Y
// and Z. None of the three is negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline base::colorimetry::Xyz ToXyz(
    const SampledSpectrum& radiance, const PathWavelengths& wavelengths,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  ObserverSample sums;
  const auto add = [&](float light,
                       base::quantity::Nanometers<float> wavelength,
                       density::WavelengthDensity density) {
    const ObserverSample seen = ObserverAt(wavelength, tables);
    const float weighed = light / density;
    sums.x += weighed * seen.x;
    sums.y += weighed * seen.y;
    sums.z += weighed * seen.z;
  };
  const auto& [first, second, third, fourth] = radiance.Lanes();
  add(first, std::get<0>(wavelengths.lanes),
      std::get<0>(wavelengths.densities));
  add(second, std::get<1>(wavelengths.lanes),
      std::get<1>(wavelengths.densities));
  add(third, std::get<2>(wavelengths.lanes),
      std::get<2>(wavelengths.densities));
  add(fourth, std::get<3>(wavelengths.lanes),
      std::get<3>(wavelengths.densities));
  constexpr float kMean = 1.0F / static_cast<float>(density::kPathWavelengths);
  return {.xyz = {kMean * sums.x, kMean * sums.y, kMean * sums.z}};
}

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
