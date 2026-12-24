// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a light's color temperature (see
// include/umbra/render/backend/spectrum/blackbody.h).
//
// A temperature of 6500 K must leave a light as it is, and any other must keep
// how bright the light looks. The tests add up the luminance over the
// observer's table to check that. The shape of the spectrum is checked against
// a source other than umbra. The CIE publishes a table of its standard
// illuminant A, the light of a blackbody at 2856 K. Scenes may hold absurd
// temperatures, so the tests also go from 1 K to 10³⁰ K, and expect finite
// numbers.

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

// The tint of `blackbody` at `wavelength`. All four wavelengths of the path are
// `wavelength`, so the test can ask for any one, up to the end of the visible
// range.
float TintOf(const Blackbody& blackbody,
             base::quantity::Nanometers<float> wavelength) {
  const PathWavelengths wavelengths{
      .lanes = {wavelength, wavelength, wavelength, wavelength},
      .densities = {},
  };
  return TintAt(blackbody, wavelengths).Lanes().front();
}

// Planck's law at 6500 K and `nanometers`, without the factors that are the
// same at every wavelength.
double PlanckAtWhite(double nanometers) {
  return std::pow(nanometers, -5.0) /
         std::expm1(1.438776877e7 / (nanometers * 6500.0));
}

// A light of 6500 K keeps its color: the tint is 1 at wavelengths across the
// whole range.
TEST(BlackbodyTest, WhiteTemperatureTintsNothing) {
  const Blackbody white = BlackbodyOf(kWhiteTemperature);
  for (const float nanometers : {360.0F, 450.0F, 555.0F, 700.0F, 829.0F}) {
    EXPECT_NEAR(TintOf(white, base::quantity::Nanometers<float>(nanometers)),
                1.0F, 1e-5F)
        << nanometers << " nm";
  }
}

// A temperature changes the color of a white light, and not how bright it
// looks. The test adds up the luminance of white with the tint and without it,
// from 500 to 20000 K, and the two sums agree.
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

// The tint has the shape of a blackbody's spectrum. The tint at 2856 K, times
// Planck's law at 6500 K, is the light of a blackbody at 2856 K, which is
// illuminant A. CIE 015:2018, table 5, gives it as 14.7080 at 400 nm and
// 198.261 at 700 nm. The table scales it to 100 at 560 nm, and so does the
// test.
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

// No temperature that a scene may hold makes a light infinite, negative or NaN.
// The test goes from 1 K, where the exponentials alone would overflow, to
// 10³⁰ K.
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
