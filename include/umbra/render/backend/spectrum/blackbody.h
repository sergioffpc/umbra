// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The color temperature of a light, as a spectrum that multiplies the spectrum
// of the light's color (docs/adr/0007-spectral-rendering-from-acescg.md). Host
// code computes one number per light at the commit. The rest is single-source,
// on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// A hot body glows, and its color depends on its temperature alone: a candle at
// 1900 K is orange, the sun at about 5800 K is nearly white. Such a body is a
// blackbody, and Planck's law B(λ, T) gives its light at each wavelength λ.
// include/umbra/render/frontend/delegate/light.h owns that law.
//
// The tint. UsdLux takes 6500 K for white. A light of that temperature shows
// its color as the artist set it, and any other temperature tints it. The
// light's color is already a spectrum
// (include/umbra/render/backend/spectrum/uplift.h). The temperature T
// multiplies that spectrum by the ratio of two blackbodies:
//
//   k(T) · B(λ, T) / B(λ, 6500 K)
//
// At 6500 K the ratio is 1 at every wavelength. Below 6500 K it favors the red,
// and above it the blue.
//
// The scale k(T) keeps the luminance. A hotter blackbody is also brighter, but
// UsdLux states a light's brightness apart from its temperature. So k(T) gives
// a white light the same luminance at any temperature:
//
//   1 / k(T) = ∫ ȳ(λ) W(λ) B(λ, T) / B(λ, 6500 K) dλ / ∫ ȳ(λ) W(λ) dλ
//
// Here ȳ is how bright the eye finds each wavelength, and W is the spectrum of
// white (include/umbra/render/backend/spectrum/observer.h).
//
// Computing the ratio. All but the exponentials of Planck's law cancels. With
// a = h c / k_B = 1.438776877 × 10⁷ nm·K:
//
//   B(λ, T) / B(λ, 6500 K) = (exp(a / 6500 λ) − 1) / (exp(a / T λ) − 1)
//
// At 1000 K and 360 nm the exponent is 40. Below about 450 K the exponential
// overflows a float. So the code subtracts logarithms and takes one exponential
// of the difference, with ln(eˣ − 1) = x + ln(1 − e⁻ˣ). No temperature above 0
// overflows that.
//
// Sources:
// - BIPM, "The International System of Units (SI)", SI Brochure, 9th edition,
//   2019, https://www.bipm.org/en/publications/si-brochure; section 2.2, the
//   constants h, c and k_B.
// - Pixar, the UsdLux schema, third_party/OpenUSD/pxr/usd/usdLux/schema.usda;
//   LightAPI's inputs:colorTemperature, white at 6500 K.

#pragma once

#include <array>
#include <cmath>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// The temperature at which a light shows its color untinted.
inline constexpr base::quantity::Kelvins<float> kWhiteTemperature(6500.0F);

// The tint of a light's temperature, ready to evaluate; white by default.
struct Blackbody {
  // T: above 0 K and finite.
  base::quantity::Kelvins<float> temperature = kWhiteTemperature;
  // ln k(T).
  float log_scale = 0.0F;
};

namespace blackbody_internal {

// a = h c / k_B, in nanometers times kelvins.
inline constexpr double kSecondRadiation = 1.438776877e7;

// ln(eˣ − 1), for x above 0.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T LogExpMinusOne(T exponent)
    UMBRA_NONBLOCKING {
  return exponent + std::log(-std::expm1(-exponent));
}

// ln(B(λ, T) / B(λ, 6500 K)) at `wavelength`, T being `temperature`. The
// constant a is in nanometers times kelvins. So it divides by the numbers
// of a wavelength in nanometers and of a temperature in kelvins.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T LogRatio(
    base::quantity::Nanometers<T> wavelength,
    base::quantity::Kelvins<T> temperature) UMBRA_NONBLOCKING {
  const T over_wavelength =
      static_cast<T>(kSecondRadiation) / wavelength.Value();
  return LogExpMinusOne(over_wavelength /
                        static_cast<T>(kWhiteTemperature.Value())) -
         LogExpMinusOne(over_wavelength / temperature.Value());
}

}  // namespace blackbody_internal

// The tint of a light at `temperature`, above 0 K and finite. Host code,
// run once per light at each commit.
[[nodiscard]] Blackbody BlackbodyOf(base::quantity::Kelvins<float> temperature);

// What `blackbody` multiplies the light at each of `wavelengths` by. Each
// factor is finite and not negative, and is 1 at 6500 K.
UMBRA_HOST_DEVICE [[nodiscard]] inline SampledSpectrum TintAt(
    const Blackbody& blackbody,
    const PathWavelengths& wavelengths) UMBRA_NONBLOCKING {
  UMBRA_EXPECTS(blackbody.temperature > base::quantity::Kelvins<float>() &&
                    base::math::IsFinite(blackbody.temperature.Value()) &&
                    base::math::IsFinite(blackbody.log_scale),
                "the sync keeps no temperature that is not above 0 K");
  const auto tint =
      [&](base::quantity::Nanometers<float> wavelength) UMBRA_NONBLOCKING {
        return std::exp(
            blackbody.log_scale +
            blackbody_internal::LogRatio(wavelength, blackbody.temperature));
      };
  return SampledSpectrum({
      tint(std::get<0>(wavelengths.lanes)),
      tint(std::get<1>(wavelengths.lanes)),
      tint(std::get<2>(wavelengths.lanes)),
      tint(std::get<3>(wavelengths.lanes)),
  });
}

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
