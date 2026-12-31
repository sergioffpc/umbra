// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the observer (see include/umbra/render/backend/spectrum/observer.h).
//
// One path gives only an estimate of a light's X, Y and Z. Their average over
// many paths has to be the right value. The tests take paths whose heroes are
// spread evenly over the visible range, and check the average for two lights
// whose X, Y and Z are known. Light of 1 at every wavelength is the
// equal-energy white, whose X, Y and Z the CIE's curves make 1. umbra's white
// has those of ACEScg's white.

#include "umbra/render/backend/spectrum/observer.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <memory>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/uniform_number.h"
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

// The average of what `paths` paths see of `light`. `light` is callable as
// SampledSpectrum(const PathWavelengths&). The heroes of the paths lie at the
// middles of `paths` equal parts of the visible range.
template <typename Light>
std::array<double, 3> Seen(const SpectralTables& tables, const Light& light,
                           int paths) {
  std::array<double, 3> mean{};
  for (int path = 0; path < paths; ++path) {
    const PathWavelengths wavelengths =
        SampleWavelengths(base::quantity::UniformNumber(
            (static_cast<float>(path) + 0.5F) / static_cast<float>(paths)));
    const base::colorimetry::Xyz sample =
        ToXyz(light(wavelengths), wavelengths, tables);
    for (std::size_t channel = 0; channel < mean.size(); ++channel) {
      mean.at(channel) += static_cast<double>(sample.xyz.at(channel)) / paths;
    }
  }
  return mean;
}

// Enough paths that their average is the exact value to about 10⁻⁶. The curves
// are straight lines over 5 nm, and the wavelengths of all the paths together
// lie 0.03 nm apart.
constexpr int kPaths = 4096;

// Light of 1 at every wavelength has X, Y and Z of 1. X is off by about 0.0001
// and Z by 0.0003, because the areas under the three curves of the CIE are only
// nearly the same.
TEST(ObserverTest, SeesAConstantSpectrumAsTheEqualEnergyWhite) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  const std::array<double, 3> seen = Seen(
      *tables, [](const PathWavelengths&) { return SampledSpectrum(1.0F); },
      kPaths);
  EXPECT_NEAR(seen.at(0), 1.0, 1e-4);
  EXPECT_NEAR(seen.at(1), 1.0, 1e-5);
  EXPECT_NEAR(seen.at(2), 1.0, 1e-3);
}

// The white of the tables has the X, Y and Z of ACEScg's white. The average
// over the paths of the light of white gives them.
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

// White holds light at every wavelength, so whatever a surface reflects shows
// under it. Every sample of the white lies well above 0.
TEST(ObserverTest, HasAWhiteWithEveryWavelength) {
  const std::unique_ptr<const SpectralTables> tables = Tables();
  for (const ObserverSample& sample : tables->observer) {
    EXPECT_GT(sample.white, 0.1F);
    EXPECT_LT(sample.white, 2.0F);
  }
}

// An eye sees best in the green, and least at the ends of the range. The curve
// of Y peaks at 555 nm, where the CIE places the peak, with the value 1 over
// the area of 106.857 nm. Midway between two samples, the curve is their
// average.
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

// The table holds the visible range alone. A debug build stops at 900 nm, which
// lies outside it.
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
