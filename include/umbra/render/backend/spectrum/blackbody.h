// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The color temperature of a light, as a spectrum that multiplies the spectrum
// of the light's color (docs/adr/0007-spectral-rendering-from-acescg.md). Host
// code computes one number per light at the commit. The rest is single-source,
// on the hot path, without allocating
// (docs/adr/0003-no-allocations-on-the-hot-path.md).
//
// Color temperature. A hot body glows, and its temperature alone sets the color
// of the glow. A candle at 1900 K is orange, and the sun at about 5800 K is
// nearly white. Such a body is a blackbody. Planck's law gives how much light
// B(λ, T) it sends out at each wavelength λ, when its temperature is T.
// include/umbra/render/frontend/delegate/light.h owns the blackbody and the
// law. An artist who sets a temperature on a light asks for the color of that
// glow.
//
// The tint. A light also has a color of its own, and the temperature has to
// change that color, not replace it. UsdLux, the part of OpenUSD that describes
// lights, takes 6500 K for white. At 6500 K, a light shows its color as the
// artist set it. Any other temperature tints it. So the question is how a
// blackbody of T differs from one of 6500 K, and a division answers it,
// wavelength by wavelength:
//
//   B(λ, T) / B(λ, 6500 K)
//
// This ratio is a spectrum. At 6500 K it is 1 everywhere, and changes nothing.
// Below 6500 K it is larger in the red than in the blue, and above 6500 K the
// other way around. The light's color is a spectrum as well
// (include/umbra/render/backend/spectrum/uplift.h), and the two are multiplied.
//
// The scale. The ratio changes more than the color. A hotter blackbody is
// brighter at every wavelength, and one of 3200 K gives only 0.0155 of the
// light that one of 6500 K gives at 550 nm. But UsdLux has other controls for
// how bright a light is, and the temperature should leave the brightness alone.
// So the ratio is multiplied by one number, k(T), the same for all wavelengths.
// It is chosen so that a white light keeps its luminance, which is how bright
// it looks to an eye.
//
// For example, k is 59.7 at 3200 K, and 0.232 at 10000 K. The table gives the
// ratio and the tint, which is k times the ratio:
//
//   wavelength        450 nm    550 nm    650 nm
//   3200 K, ratio     0.0062    0.0155    0.0289
//   3200 K, tint      0.37      0.92      1.73     more red, less blue
//   10000 K, ratio    5.79      4.33      3.57
//   10000 K, tint     1.34      1.01      0.83     more blue, less red
//
// To find k(T), take the white light, and add up how bright all its wavelengths
// look, with the ratio and without it. Without the ratio, that is the sum of
// ȳ(λ) W(λ) over all wavelengths. Here W is the spectrum of white, and ȳ says
// how bright an eye finds each wavelength
// (include/umbra/render/backend/spectrum/observer.h, which also explains the
// sign ∫). k(T) is the second sum divided by the first:
//
//   1 / k(T) = ∫ ȳ(λ) W(λ) B(λ, T) / B(λ, 6500 K) dλ / ∫ ȳ(λ) W(λ) dλ
//
// Computing the ratio. In a division of two blackbodies, most of Planck's law
// is the same above and below, and cancels. What is left holds one constant,
// a = h c / k_B = 1.438776877 × 10⁷ nm·K:
//
//   B(λ, T) / B(λ, 6500 K) = (exp(a / (6500 K · λ)) − 1) / (exp(a / (T λ)) − 1)
//
// A float cannot hold these exponentials at low temperatures. At 1000 K and
// 360 nm the exponent is 40. Below about 450 K it passes 88, and the
// exponential is larger than the largest float. So the code works with
// logarithms, which stay small. The logarithm of a quotient is the difference
// of two logarithms. The code subtracts them, adds the logarithm of k(T), and
// takes one exponential at the end. Each logarithm is computed as
//
//   ln(eˣ − 1) = x + ln(1 − e⁻ˣ)
//
// where e⁻ˣ never overflows. At 1 K, x is about 40000, which a float holds with
// ease.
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

// What a light's temperature needs to tint it: the temperature, and the scale
// that keeps the light's luminance. The default, 6500 K, tints nothing.
struct Blackbody {
  // T: above 0 K and finite.
  base::quantity::Kelvins<float> temperature = kWhiteTemperature;
  // The logarithm of the scale, ln k(T).
  float log_scale = 0.0F;
};

namespace blackbody_internal {

// a = h c / k_B, in nanometers times kelvins.
inline constexpr double kSecondRadiation = 1.438776877e7;

// ln(eˣ − 1), for x above 0. It does not overflow where eˣ would.
template <typename T>
UMBRA_HOST_DEVICE [[nodiscard]] inline T LogExpMinusOne(T exponent)
    UMBRA_NONBLOCKING {
  return exponent + std::log(-std::expm1(-exponent));
}

// ln(B(λ, T) / B(λ, 6500 K)) at `wavelength`, T being `temperature`. The
// constant a is in nanometers times kelvins. So it is divided by a number of
// nanometers and by a number of kelvins, and what is left has no unit.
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

// What `blackbody` multiplies the light at each of `wavelengths` by: k(T) times
// the ratio of the two blackbodies. Each factor is finite and not negative, and
// is 1 at 6500 K.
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
