// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the light of a path becomes a color: the reduction of four wavelengths
// to CIE XYZ through the standard observer, and the spectrum of the light
// that looks white. Single-source, and never allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md). What X, Y and Z are, and
// ACEScg, is include/umbra/device/colorimetry.h's.
//
// The reduction. A spectrum L(λ) looks like
//
//   X = (1/k) ∫ L(λ) x̄(λ) dλ,   k = ∫ ȳ(λ) dλ
//
// and Y and Z alike, with the responses x̄, ȳ and z̄ of the CIE 1931 2°
// standard observer, over the visible range. Divided by k, light of 1 at
// every wavelength has Y = 1, so that Y keeps the unit of L. It has X and Z
// of 1 too, very nearly, since the CIE scaled its curves to the same area:
// this is the equal-energy white. A path knows L at four wavelengths λₖ,
// each drawn with a density p(λₖ), and the mean of four estimates of the
// integral is one (include/umbra/sampling/sampler.h):
//
//   X ≈ (1/4) Σₖ L(λₖ) x̄(λₖ) / (k p(λₖ))
//
// The film adds these up; a single sample is a color far from the right one,
// and their mean converges to it.
//
// White. The equal-energy white is not ACEScg's, and a surface has no color
// in the dark: what is seen is its reflectance times the light that falls on
// it. The RGB color authored for a surface says how it looks under the white
// of its color space, so a reflectance of 1 must reach the film as ACEScg's
// (1, 1, 1), and does when the light that falls on it has that white's XYZ.
// Many spectra do. umbra takes the one nature shows: daylight, whose spectrum
// Judd, MacAdam and Wyszecki found to be, at any hour and under any sky, very
// nearly a mean S₀(λ) and two corrections,
//
//   W(λ) ∝ S₀(λ) + M₁ S₁(λ) + M₂ S₂(λ)
//
// the first toward blue or yellow, the second toward pink or green. M₁ and
// M₂ are the two that give W the chromaticity of ACEScg's white, solved
// against these very tables rather than taken from the CIE's rounded
// formula, so that white is white to float's rounding. W is then scaled to
// a luminance of 1.
//
// The tables. The curves are the CIE's, every 5 nm, linear between: so their
// products' integrals, the k above and the solution for W, are exact, and
// what a path samples converges to just those.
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

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/core/single_source.h"
#include "umbra/device/colorimetry.h"
#include "umbra/math/scalar.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/spectral_density.h"
#include "umbra/spectrum/sampled_spectrum.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum {

// The observer's response and the white at `wavelength`, within the visible
// range, from `tables`: linear between the two samples about it.
UMBRA_HOST_DEVICE [[nodiscard]] inline ObserverSample ObserverAt(
    core::Nanometers<float> wavelength,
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
      .x = math::Lerp(before.x, after.x, fraction),
      .y = math::Lerp(before.y, after.y, fraction),
      .z = math::Lerp(before.z, after.z, fraction),
      .white = math::Lerp(before.white, after.white, fraction),
  };
}

// The light of ACEScg's white, of luminance 1, at `wavelengths`.
UMBRA_HOST_DEVICE [[nodiscard]] inline SampledSpectrum WhiteAt(
    const PathWavelengths& wavelengths,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  const auto white = [&](core::Nanometers<float> wavelength) {
    return ObserverAt(wavelength, tables).white;
  };
  return SampledSpectrum({
      white(std::get<0>(wavelengths.lanes)),
      white(std::get<1>(wavelengths.lanes)),
      white(std::get<2>(wavelengths.lanes)),
      white(std::get<3>(wavelengths.lanes)),
  });
}

// What the observer sees of `radiance`, a path's light at its `wavelengths`,
// finite and not negative: one sample of its X, Y and Z, whose mean over
// paths is the light's. None is negative.
UMBRA_HOST_DEVICE [[nodiscard]] inline device::Xyz ToXyz(
    const SampledSpectrum& radiance, const PathWavelengths& wavelengths,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  float x = 0.0F;
  float y = 0.0F;
  float z = 0.0F;
  const auto add = [&](float light, core::Nanometers<float> wavelength,
                       sampling::WavelengthDensity density) {
    const ObserverSample seen = ObserverAt(wavelength, tables);
    const float weighed = light / density;
    x += weighed * seen.x;
    y += weighed * seen.y;
    z += weighed * seen.z;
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
  constexpr float kMean = 1.0F / static_cast<float>(sampling::kPathWavelengths);
  return {.xyz = {kMean * x, kMean * y, kMean * z}};
}

}  // namespace umbra::spectrum

UMBRA_ASSUME_NONNULL_END
