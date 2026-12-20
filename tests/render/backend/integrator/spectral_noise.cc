// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How NoiseOf computes the noise of a color (spectral_noise.h):
//
// 1. Take hero wavelengths evenly over the visible range. Uplift the color
//    at each hero's four wavelengths. Light a reflectance with the white, as
//    the placeholder integrator does.
// 2. Sum the XYZ of each hero, and the square of that XYZ. The variance is
//    the mean of the squares minus the square of the mean.

#include "spectral_noise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/uplift.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::integrator::testing {
namespace {

// What the observer sees of `color`, of `kind`, at `wavelengths`.
base::colorimetry::Xyz SeenAt(const base::colorimetry::Color& color,
                              spectrum::SpectralKind kind,
                              const spectrum::PathWavelengths& wavelengths,
                              const spectrum::SpectralTables& tables) {
  spectrum::SampledSpectrum light =
      spectrum::Uplift(color, kind, wavelengths, tables);
  if (kind != spectrum::SpectralKind::kIlluminant) {
    light = light * spectrum::WhiteAt(wavelengths, tables);
  }
  return spectrum::ToXyz(light, wavelengths, tables);
}

}  // namespace

SpectralNoise NoiseOf(const base::colorimetry::Color& color,
                      spectrum::SpectralKind kind) {
  std::vector<spectrum::SpectralTables> tables(1);
  spectrum::InitializeSpectralTables(tables.front());
  constexpr int kPoints = 4096;
  std::array<double, 3> means{};
  std::array<double, 3> squares{};
  for (int point = 0; point < kPoints; ++point) {
    const float hero =
        (static_cast<float>(point) + 0.5F) / static_cast<float>(kPoints);
    const base::colorimetry::Xyz seen =
        SeenAt(color, kind, spectrum::SampleWavelengths(hero), tables.front());
    for (std::size_t channel = 0; channel < means.size(); ++channel) {
      const auto value = static_cast<double>(seen.xyz.at(channel));
      means.at(channel) += value / kPoints;
      squares.at(channel) += value * value / kPoints;
    }
  }
  SpectralNoise noise{.limit = base::colorimetry::ToXyz(color),
                      .deviations = {}};
  for (std::size_t channel = 0; channel < means.size(); ++channel) {
    const double mean = means.at(channel);
    noise.deviations.at(channel) =
        std::sqrt(std::max(squares.at(channel) - (mean * mean), 0.0));
  }
  return noise;
}

double ToleranceOf(const SpectralNoise& noise, std::size_t channel,
                   double largest, std::uint64_t samples) {
  return (kDeviations * noise.deviations.at(channel) /
          std::sqrt(static_cast<double>(samples))) +
         (kUpliftError * std::max(largest, 1.0));
}

}  // namespace umbra::render::backend::integrator::testing
