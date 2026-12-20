// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a light's color temperature (see
// include/umbra/render/backend/spectrum/blackbody.h).
//
// A temperature of 6500 K must leave a light as it is. Any temperature must
// keep the light's luminance. The tests integrate the luminance over the
// observer's table. An independent source checks the shape of the spectrum.
// The CIE's standard illuminant A is a blackbody at 2856 K, and the CIE
// publishes its table. Scenes may hold absurd temperatures. So the tests go
// from 1 K to 10³⁰ K, and expect finite numbers.

#include "umbra/render/backend/spectrum/blackbody.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <memory>

#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::spectrum {
namespace {

// The tint of `blackbody` at `wavelength`. Every wavelength of the path is
// `wavelength`, so the test reaches the last of the visible range too.
float TintOf(const Blackbody& blackbody,
             base::quantity::Nanometers<float> wavelength) {
  const PathWavelengths wavelengths{
      .lanes = {wavelength, wavelength, wavelength, wavelength},
      .densities = {},
  };
  return TintAt(blackbody, wavelengths).Lanes().front();
}

// Planck's law at 6500 K and `nanometers`, up to the factors that do not
// depend on the wavelength.
double PlanckAtWhite(double nanometers) {
  return std::pow(nanometers, -5.0) /
         std::expm1(1.438776877e7 / (nanometers * 6500.0));
}

TEST(BlackbodyTest, WhiteTemperatureTintsNothing) {
  const Blackbody white = BlackbodyOf(kWhiteTemperature);
  for (const float nanometers : {360.0F, 450.0F, 555.0F, 700.0F, 829.0F}) {
    EXPECT_NEAR(TintOf(white, base::quantity::Nanometers<float>(nanometers)),
                1.0F, 1e-5F)
        << nanometers << " nm";
  }
}

TEST(BlackbodyTest, AnyTemperatureKeepsTheLuminance) {
  const auto tables = std::make_unique<SpectralTables>();
  InitializeSpectralTables(*tables);
  for (const float temperature :
       {500.0F, 1900.0F, 3200.0F, 6500.0F, 20000.0F}) {
    const Blackbody blackbody =
        BlackbodyOf(base::quantity::Kelvins<float>(temperature));
    double white = 0.0;
    double tinted = 0.0;
    for (std::size_t step = 0; step < kObserverSamples; ++step) {
      const base::quantity::Nanometers<float> wavelength =
          kShortestWavelength + (static_cast<float>(step) * kObserverStep);
      const ObserverSample seen = ObserverAt(wavelength, *tables);
      const double light =
          static_cast<double>(seen.y) * static_cast<double>(seen.white);
      white += light;
      tinted += light * static_cast<double>(TintOf(blackbody, wavelength));
    }
    EXPECT_NEAR(tinted / white, 1.0, 1e-4) << temperature << " K";
  }
}

// CIE 015:2018, table 5: illuminant A is 14.7080 at 400 nm and 198.261 at
// 700 nm. The table scales it to 100 at 560 nm.
TEST(BlackbodyTest, MatchesIlluminantA) {
  const Blackbody blackbody =
      BlackbodyOf(base::quantity::Kelvins<float>(2856.0F));
  const auto spectrum = [&](float nanometers) {
    return static_cast<double>(TintOf(
               blackbody, base::quantity::Nanometers<float>(nanometers))) *
           PlanckAtWhite(static_cast<double>(nanometers));
  };
  EXPECT_NEAR(100.0 * spectrum(400.0F) / spectrum(560.0F), 14.708, 0.015);
  EXPECT_NEAR(100.0 * spectrum(700.0F) / spectrum(560.0F), 198.261, 0.2);
}

TEST(BlackbodyTest, IsFiniteAtAnyTemperature) {
  for (const float temperature : {1.0F, 100.0F, 1e5F, 1e30F}) {
    const Blackbody blackbody =
        BlackbodyOf(base::quantity::Kelvins<float>(temperature));
    for (const float nanometers : {360.0F, 555.0F, 829.0F}) {
      const float tint =
          TintOf(blackbody, base::quantity::Nanometers<float>(nanometers));
      EXPECT_TRUE(std::isfinite(tint)) << temperature << " K";
      EXPECT_GE(tint, 0.0F) << temperature << " K";
    }
  }
}

}  // namespace
}  // namespace umbra::render::backend::spectrum
