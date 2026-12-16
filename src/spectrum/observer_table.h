// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Makes the observer's part of the spectral tables from the CIE's curves; what
// it holds and why is in include/umbra/spectrum/observer.h.

#pragma once

#include <array>

#include "umbra/core/safety.h"
#include "umbra/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum::build {

// The observer's responses over the integral of ȳ, and the daylight that
// looks like ACEScg's white, of luminance 1, at each wavelength of the table.
[[nodiscard]] std::array<ObserverSample, kObserverSamples> MakeObserver();

}  // namespace umbra::spectrum::build

UMBRA_ASSUME_NONNULL_END
