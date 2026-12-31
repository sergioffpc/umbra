// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Makes the observer's part of the spectral tables from the curves of the CIE:
// how an eye responds to each wavelength, and the spectrum of white.
// include/umbra/render/backend/spectrum/observer.h explains both.

#pragma once

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum::build {

// At each wavelength of the table: the observer's responses, divided by the
// area under ȳ, and the daylight that looks like ACEScg's white, of luminance
// 1.
[[nodiscard]] std::array<ObserverSample, kObserverSamples> MakeObserver();

}  // namespace umbra::render::backend::spectrum::build

UMBRA_ASSUME_NONNULL_END
