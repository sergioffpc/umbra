// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the observer (see include/umbra/render/backend/spectrum/observer.h).
// A spectrum's X, Y and Z are the mean of what paths see of it. The paths'
// heroes spread evenly across the visible range. Light of 1 at every wavelength
// gives the equal-energy white, which the CIE scaled its curves for. umbra's
// white gives ACEScg's white.

#include "umbra/render/backend/spectrum/observer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <memory>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::spectrum {
namespace {

// The spectral tables, initialized.
std::unique_ptr<const SpectralTables> Tables() {
  auto tables = std::make_unique<SpectralTables>();
  InitializeSpectralTables(*tables);
  return tables;
}

// The mean of what `paths` paths see of `light`. `light` is callable as
// SampledSpectrum(const PathWavelengths&). The paths' heroes lie at the
// middles of `paths` equal parts of the visible range.
template <typename Light>
std::array<double, 3> Seen(const SpectralTables& tables, const Light& light,
                           int paths) {
  std::array<double, 3> mean{};
  for (int path = 0; path < paths; ++path) {
    const PathWavelengths wavelengths = SampleWavelengths(
        (static_cast<float>(path) + 0.5F) / static_cast<float>(paths));
    const base::colorimetry::Xyz sample =
        ToXyz(light(wavelengths), wavelengths, tables);
    for (std::size_t channel = 0; channel < mean.size(); ++channel) {
      mean.at(channel) += static_cast<double>(sample.xyz.at(channel)) / paths;
    }
  }
  return mean;
}

// Enough paths that the midpoints' mean is the integral to about 10⁻⁶. The
// curves are linear over 5 nm, and the paths' wavelengths sample them every
// 0.03 nm.
constexpr int kPaths = 4096;

// The CIE scaled its curves to one area, to five digits.
TEST(ObserverTest, SeesAConstantSpectrumAsTheEqualEnergyWhite) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  const std::array<double, 3> seen = Seen(
      *tables, [](const PathWavelengths&) { return SampledSpectrum(1.0F); },
      kPaths);
  EXPECT_NEAR(seen.at(0), 1.0, 1e-4);
  EXPECT_NEAR(seen.at(1), 1.0, 1e-5);
  EXPECT_NEAR(seen.at(2), 1.0, 1e-3);
}

TEST(ObserverTest, SeesWhiteAsTheWhiteOfAcescg) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  const std::array<double, 3> seen = Seen(
      *tables,
      [&](const PathWavelengths& wavelengths) {
        return WhiteAt(wavelengths, *tables);
      },
      kPaths);
  for (std::size_t channel = 0; channel < seen.size(); ++channel) {
    EXPECT_NEAR(seen.at(channel),
                base::colorimetry::kAcescgWhite.xyz.at(channel), 1e-5);
  }
}

// Daylight has no dark wavelength. So the light that a surface is seen under
// hides no surface.
TEST(ObserverTest, HasAWhiteWithEveryWavelength) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  for (const ObserverSample& sample : tables->observer) {
    EXPECT_GT(sample.white, 0.1F);
    EXPECT_LT(sample.white, 2.0F);
  }
}

// The eye sees least at the ends of the range. It sees most of Y at 555 nm,
// where the CIE places the peak. Midway between two samples, the response is
// their mean.
TEST(ObserverTest, PeaksInGreen) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  const float peak =
      ObserverAt(base::quantity::Nanometers<float>(555.0F), *tables).y;
  EXPECT_FLOAT_EQ(peak * 106.857F, 1.0F);
  for (const float wavelength : {360.0F, 550.0F, 560.0F, 830.0F}) {
    EXPECT_LT(
        ObserverAt(base::quantity::Nanometers<float>(wavelength), *tables).y,
        peak)
        << wavelength;
  }
  const float next =
      ObserverAt(base::quantity::Nanometers<float>(560.0F), *tables).y;
  EXPECT_FLOAT_EQ(
      ObserverAt(base::quantity::Nanometers<float>(557.5F), *tables).y,
      0.5F * (peak + next));
}

#ifndef NDEBUG

TEST(ObserverDeathTest, AbortsOnAnInvisibleWavelength) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const std::unique_ptr<const SpectralTables> tables = Tables();
  EXPECT_DEATH(static_cast<void>(ObserverAt(
                   base::quantity::Nanometers<float>(900.0F), *tables)),
               "fatal: invariant broken: precondition");
}

#endif

}  // namespace
}  // namespace umbra::render::backend::spectrum
