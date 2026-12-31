// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tables that the spectral code reads as it renders:
//
// - How an eye responds to each wavelength, and the spectrum of white.
//   include/umbra/render/backend/spectrum/observer.h says what they mean.
// - The numbers that turn a color into a spectrum.
//   include/umbra/render/backend/spectrum/uplift.h says what they mean.
//
// When they are computed. The numbers of the second table are the answers to
// some 98000 small searches, one per color. The searches take seconds, too long
// to repeat each time umbra starts. Their results weigh about a megabyte, too
// much to keep beside the sources. So the build computes the tables, with a
// program of its own (src/render/backend/spectrum/make_spectral_tables.cc). It
// then embeds their bytes in umbra.
//
// Where they are read from. The tables are plain data, the same for every
// scene. Each device holds a copy in its own memory, because a device reads no
// memory but its own while it renders
// (docs/adr/0013-devices-render-from-their-own-memory.md).
// InitializeSpectralTables makes the copy, once per device, before the device
// renders.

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

// What the tables hold at one wavelength. Between two wavelengths, each value
// lies on the straight line from one to the other.
struct ObserverSample {
  // The observer's curves x̄, ȳ and z̄, each divided by the area under ȳ, so per
  // nanometer.
  float x = 0.0F;
  float y = 0.0F;
  float z = 0.0F;
  // The spectrum of white, whose luminance is 1.
  float white = 0.0F;
};

// The number of nodes along each axis of the uplift's table. More nodes make a
// smaller error and a larger table. With 32, the error is the one that
// include/umbra/render/backend/spectrum/uplift.h states, and the table takes
// about a megabyte.
inline constexpr std::size_t kUpliftResolution = 32;
// The number of polynomials in one of the table's three parts. Each part holds
// the colors whose largest channel is the same.
inline constexpr std::size_t kUpliftPart =
    kUpliftResolution * kUpliftResolution * kUpliftResolution;

// The coefficients c₂, c₁ and c₀ of a parabola, in that order
// (include/umbra/render/backend/spectrum/uplift.h).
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
