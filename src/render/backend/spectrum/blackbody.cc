// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Computes k(T), the scale that keeps a light's luminance at any color
// temperature (see include/umbra/render/backend/spectrum/blackbody.h).
//
// How:
//
// 1. 1/k(T) is a weighted mean of B(λ, T) / B(λ, 6500 K) over the observer's
//    table. The weight of a wavelength is ȳ W, its share of the luminance of
//    white.
// 2. At a low temperature the ratios span more orders of magnitude than a
//    double holds. So the code divides them by the largest of them, and adds
//    its logarithm back: Σ wᵢ exp(gᵢ) = exp(g_max) Σ wᵢ exp(gᵢ − g_max).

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
