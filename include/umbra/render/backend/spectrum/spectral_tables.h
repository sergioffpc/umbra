// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tables that the spectral code reads as it renders:
//
// - The response of the observer and the spectrum of white.
//   include/umbra/render/backend/spectrum/observer.h says what they mean.
// - The polynomials that uplift a color.
//   include/umbra/render/backend/spectrum/uplift.h says what they mean.
//
// The tables are plain data, the same for every scene. So each device holds a
// copy in its own memory, made once before it renders
// (docs/adr/0013-devices-render-from-their-own-memory.md). The device holds
// the sampler's cache the same way
// (include/umbra/render/backend/sampler/sampler.h).
//
// The build computes the tables
// (src/render/backend/spectrum/make_spectral_tables.cc). Solving for the
// polynomials takes seconds, too long to repeat each time umbra starts. The
// tables weigh a megabyte, too much to keep beside the sources. The program
// embeds their bytes, and InitializeSpectralTables copies them out.

#pragma once

#include <array>
#include <cstddef>
#include <type_traits>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum {

// The step between two wavelengths of the observer's table, and the number of
// wavelengths. The table spans the visible range from end to end.
inline constexpr base::quantity::Nanometers<float> kObserverStep(5.0F);
// See kObserverStep.
inline constexpr std::size_t kObserverSamples = 95;
static_assert(kShortestWavelength +
                  (static_cast<float>(kObserverSamples - 1) * kObserverStep) ==
              kLongestWavelength);

// What the tables hold at one wavelength. Values are linear between two
// wavelengths.
struct ObserverSample {
  // x̄, ȳ and z̄ per nanometer, each over the integral of ȳ.
  float x = 0.0F;
  float y = 0.0F;
  float z = 0.0F;
  // The spectrum of white, whose luminance is 1.
  float white = 0.0F;
};

// The number of nodes along each axis of the uplift's table. It reaches the
// error that include/umbra/render/backend/spectrum/uplift.h states, in about a
// megabyte.
inline constexpr std::size_t kUpliftResolution = 32;
// The number of polynomials in one of the table's three parts. Each part is
// for one largest channel.
inline constexpr std::size_t kUpliftPart =
    kUpliftResolution * kUpliftResolution * kUpliftResolution;

// The coefficients c₂, c₁ and c₀ of a polynomial.
using Coefficients = std::array<float, 3>;

// The tables, some 1.1 MiB.
struct SpectralTables {
  // The observer and the white, every kObserverStep from
  // kShortestWavelength.
  std::array<ObserverSample, kObserverSamples> observer{};
  // The uplift's polynomials, laid out as
  // include/umbra/render/backend/spectrum/uplift.h reads them.
  std::array<Coefficients, 3 * kUpliftPart> polynomials{};
};
static_assert(std::is_trivially_copyable_v<SpectralTables>);

// Writes the tables that the build computed into `tables`, in the memory of
// the device that reads them. It is host code, run once per device, before
// the device renders. It neither allocates nor fails.
void InitializeSpectralTables(SpectralTables& tables);

}  // namespace umbra::render::backend::spectrum

UMBRA_ASSUME_NONNULL_END
