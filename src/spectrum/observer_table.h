// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Makes the observer's part of the spectral tables from the CIE's curves.
// include/umbra/spectrum/observer.h says what the part holds, and why.

#pragma once

#include <array>

#include "umbra/core/safety.h"
#include "umbra/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum::build {

// At each wavelength of the table: the observer's responses over the integral
// of ȳ, and the daylight that looks like ACEScg's white, of luminance 1.
[[nodiscard]] std::array<ObserverSample, kObserverSamples> MakeObserver();

}  // namespace umbra::spectrum::build

UMBRA_ASSUME_NONNULL_END
