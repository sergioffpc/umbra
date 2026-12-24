// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Computes k(T), the one number that keeps a light as bright as it is at any
// color temperature (see include/umbra/render/backend/spectrum/blackbody.h).
//
// How:
//
// 1. Take the wavelengths of the observer's table, one every 5 nm. Each has a
//    share of the luminance of white: ȳ, how bright an eye finds it, times W,
//    how much of it white holds.
// 2. Average the ratio B(λ, T) / B(λ, 6500 K) over these wavelengths. A
//    wavelength with a larger share counts more. The average is 1/k(T).
// 3. At a low temperature, the ratios are too small and too far apart for a
//    double. So the code holds their logarithms gᵢ, and finds the largest,
//    g_max. It divides every ratio by the largest ratio before it adds them up.
//    The largest then counts as 1, and those too small to be held become 0
//    without harm. At the end, the code puts the largest back, as a logarithm:
//
//   Σ wᵢ exp(gᵢ) = exp(g_max) Σ wᵢ exp(gᵢ − g_max)

#include "umbra/render/backend/spectrum/blackbody.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/scalar.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::spectrum {
namespace {

// The observer's part of the spectral tables, read once.
const std::array<ObserverSample, kObserverSamples>& Observer() {
  static const std::array<ObserverSample, kObserverSamples> kObserver = [] {
    // The tables take over a megabyte, which is too large for the stack.
    const auto tables = std::make_unique<SpectralTables>();
    InitializeSpectralTables(*tables);
    return tables->observer;
  }();
  return kObserver;
}

// The wavelength of the observer's sample `index`.
base::quantity::Nanometers<double> WavelengthOf(std::size_t index) {
  return base::quantity::Nanometers<double>(kShortestWavelength) +
         (static_cast<double>(index) *
          base::quantity::Nanometers<double>(kObserverStep));
}

}  // namespace

Blackbody BlackbodyOf(base::quantity::Kelvins<float> temperature) {
  UMBRA_EXPECTS(temperature > base::quantity::Kelvins<float>() &&
                    base::math::IsFinite(temperature.Value()),
                "the sync keeps no temperature that is not above 0 K");
  const std::array<ObserverSample, kObserverSamples>& observer = Observer();
  std::array<double, kObserverSamples> logs{};
  for (std::size_t index = 0; index < kObserverSamples; ++index) {
    logs.at(index) = blackbody_internal::LogRatio(
        WavelengthOf(index), base::quantity::Kelvins<double>(temperature));
  }
  const double largest = std::ranges::max(logs);
  double white = 0.0;
  double tinted = 0.0;
  for (std::size_t index = 0; index < kObserverSamples; ++index) {
    const ObserverSample& sample = observer.at(index);
    const double share =
        static_cast<double>(sample.y) * static_cast<double>(sample.white);
    white += share;
    tinted += share * std::exp(logs.at(index) - largest);
  }
  return {
      .temperature = temperature,
      .log_scale = static_cast<float>(std::log(white / tinted) - largest),
  };
}

}  // namespace umbra::render::backend::spectrum
