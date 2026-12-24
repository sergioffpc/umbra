// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the light of a path becomes a color. This file reduces light at four
// wavelengths to CIE XYZ, through the standard observer. It also gives the
// spectrum of the light that looks white. It owns both concepts. The code is
// single-source, and never allocates
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
// include/umbra/base/colorimetry/colorimetry.h owns what X, Y, Z and ACEScg
// are.
//
// The observer. A path carries light at some wavelengths, and an image needs
// colors. What lies between the two is an eye. An eye does not see all
// wavelengths equally well. Light of 555 nm, a green, looks bright. As much
// light at 450 nm, a blue, looks dark, and light of 300 nm cannot be seen at
// all.
//
// The CIE, the international body for light and color, measured this on a
// number of people, and averaged them into one eye: the 1931 2° standard
// observer. The 2° say that the people looked at a small patch, 2° wide. The
// observer is three curves, x̄, ȳ and z̄. Each says, for every wavelength, how
// much light of that wavelength adds to X, to Y or to Z:
//
//   x̄ │                    ▁▃▅▆▆▅▂
//     │     ▁▃▄▅▄▃▂▁   ▁▃▅▇███████▇▅▃▂▁
//     └──────────────────────────────────────────────▶ λ
//   ȳ │                ▃▄▅▅▅▄▃▁
//     │         ▁▁▂▂▃▅██████████▆▄▃▂▁▁
//     └──────────────────────────────────────────────▶ λ
//   z̄ │       ▆█▇▄
//     │      ▆████▆
//     │    ▁▅███████▅▃▁▁
//     └──────────────────────────────────────────────▶ λ
//     360       450       550       650       750  830 nm
//
// The curve ȳ is how bright each wavelength looks. It is 0.995 at 550 nm and
// 0.038 at 450 nm. So light of 550 nm looks about 26 times as bright as the
// same amount of light of 450 nm. z̄ answers to blue. x̄ answers most to orange
// and red, and a little to blue.
//
// From a spectrum to X, Y and Z. A spectrum L says how much light there is at
// each wavelength (include/umbra/render/backend/spectrum/sampled_spectrum.h). Y
// is found in three steps:
//
// 1. Cut the visible range into thin slices.
// 2. For each slice, multiply three numbers: the light there, the curve ȳ
//    there, and the width of the slice in nanometers.
// 3. Add up the products of all slices.
//
// The thinner the slices, the closer the sum comes to one number. That number
// is the integral of L times ȳ, and the sign ∫ stands for it. X and Z are found
// in the same way, with x̄ and z̄.
//
// The scale. One more division makes the numbers handy. For light of 1 at every
// wavelength, the sum for Y is the area under ȳ, which is 106.857 nm. This is
// k. umbra divides X, Y and Z by k. So light of 1 at every wavelength has a Y
// of 1, and in general Y has the unit of L. The CIE scaled its curves so that
// the areas under all three are very nearly the same. So this light has an X
// and a Z of nearly 1 too. It is called the equal-energy white.
//
//   X = (1/k) ∫ L(λ) x̄(λ) dλ,   k = ∫ ȳ(λ) dλ
//
// From a path to X, Y and Z. A path knows L at four wavelengths λₖ only. Each
// was drawn with a density p(λₖ), which is 1/470 per nanometer
// (include/umbra/render/backend/spectrum/wavelengths.h). So each one makes an
// estimate as if it spoke for all 470 nanometers: the light there, times the
// curve there, divided by k and by the density. The path gives the average of
// its four estimates (include/umbra/render/backend/sampler/sampler.h owns why
// that is right):
//
//   X ≈ (1/4) Σₖ L(λₖ) x̄(λₖ) / (k p(λₖ))
//
// For example, take light of 1 at every wavelength, so that Y should be 1. A
// path at 440, 557.5, 675 and 792.5 nm has these four estimates of Y:
//
//   0.10, 4.39, 0.10 and 0.00, whose average is 1.15
//
// Another path, at 360, 477.5, 595 and 712.5 nm, gives 0.90. Each path is off,
// and its color is off too. The film averages the paths of a pixel, and that
// average comes ever closer to the right color.
//
// White. The second half of this file answers which light looks white. A
// renderer has to choose one, because a surface has no color in the dark. What
// an eye sees of a surface is its reflectance times the light that falls on it.
// So a color that an artist gives to a surface needs a light to go with it. The
// artist means the color that the surface has under the white of the color
// space, which here is ACEScg. In particular, a surface that sends back all
// light, with a reflectance of 1 at every wavelength, has to come out as
// ACEScg's (1, 1, 1).
//
// The equal-energy white does not do that. Its X, Y and Z of 1 are
// (1.08, 0.97, 0.99) in ACEScg, a faint pink. The right light is one whose X, Y
// and Z are those of ACEScg's white.
//
// Many spectra have those X, Y and Z. umbra takes the one that nature shows:
// daylight. Judd, MacAdam and Wyszecki measured daylight at many hours and
// under many skies. They found that it is always very nearly the sum of three
// fixed curves, and only the amounts change:
//
// - S₀, the mean of all daylight;
// - S₁, a correction that shifts it toward blue or toward yellow;
// - S₂, a correction that shifts it toward pink or toward green.
//
// White W needs three amounts, one per curve, and has to meet three conditions,
// on X, on Y and on Z. So there is one answer:
//
//   W(λ) ∝ S₀(λ) + M₁ S₁(λ) + M₂ S₂(λ),   M₁ = −0.54, M₂ = −0.52
//
// The sign ∝ says that the whole is also scaled, so that the luminance Y of W
// is 1. The result is a daylight near 6000 K, a little yellower than the mean:
//
//   W │   ▁▃▄▄▅▇███▇▇▇▇▇▇▇▇▆▆▆▅▅▅▅▅▄▄▄▄▃▃▃▂▂▃▃ ▁▂▂▁▁ ▁
//     │▆▆▆████████████████████████████████████████████
//     └────────────────────────────────────────────────▶ λ
//     360       450       550       650       750  830 nm
//
// The CIE has a rounded formula for M₁ and M₂. umbra does not use it. The build
// solves for the amounts with the same tables that a render reads. So white is
// white to float's rounding.
//
// The tables. The CIE gives its curves every 5 nm. Between two of those
// wavelengths, umbra takes a curve as a straight line. The build knows that too
// when it computes k and W, so it finds the exact areas and not approximate
// ones. What the paths come closer to is those same values.
//
// Sources:
// - Commission Internationale de l'Éclairage, "Colorimetry", CIE 015:2018, 4th
//   edition, doi:10.25039/TR.015.2018; the observer and the daylight
//   components.
// - Deane B. Judd, David L. MacAdam and Günter Wyszecki, "Spectral Distribution
//   of Typical Daylight as a Function of Correlated Color Temperature", Journal
//   of the Optical Society of America 54(8), 1964, doi:10.1364/JOSA.54.001031;
//   S₀, S₁ and S₂.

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
// wavelength lies within the visible range. A wavelength between two samples of
// the table gets the values on the straight line between them.
UMBRA_HOST_DEVICE [[nodiscard]] inline ObserverSample ObserverAt(
    base::quantity::Nanometers<float> wavelength,
    const SpectralTables& tables) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(
      wavelength >= kShortestWavelength && wavelength <= kLongestWavelength,
      "a path's wavelengths are drawn from the visible range");
  const float position = (wavelength - kShortestWavelength) / kObserverStep;
  // A cell is the stretch between two samples. The last sample ends the last
  // cell, and starts none.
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

// What the observer sees of `radiance`, a path's light at its `wavelengths`.
// The radiance is finite and not negative. The result is one estimate of the
// light's X, Y and Z, and none of the three is negative. The average of the
// estimates of many paths is the light's X, Y and Z.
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
