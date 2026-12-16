// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The tables the spectral code reads as it renders: the response of the
// observer and the spectrum of white, whose meaning is
// include/umbra/spectrum/observer.h's, and the polynomials a color is
// uplifted with, whose meaning is include/umbra/spectrum/uplift.h's.
//
// They are plain data, the same for every scene, so each device holds a copy
// in its own memory, made once before it renders
// (docs/adr/0013-devices-render-from-their-own-memory.md), as it holds the
// sampler's cache (include/umbra/sampling/sampler.h).
//
// The build computes them (src/spectrum/make_spectral_tables.cc): solving for
// the polynomials takes seconds, too long to do each time umbra starts, and
// they weigh a megabyte, too much to keep beside the sources. The program
// embeds their bytes, and InitializeSpectralTables copies them out.

#pragma once

#include <array>
#include <cstddef>
#include <type_traits>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/spectrum/wavelengths.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum {

// The step between two wavelengths of the observer's table, and how many it
// has, from one end of the visible range to the other.
inline constexpr core::Nanometers<float> kObserverStep(5.0F);
// See kObserverStep.
inline constexpr std::size_t kObserverSamples = 95;
static_assert(kShortestWavelength +
                  (static_cast<float>(kObserverSamples - 1) * kObserverStep) ==
              kLongestWavelength);

// What the tables hold at one wavelength, linear between two of them.
struct ObserverSample {
  // x̄, ȳ and z̄ per nanometer, each over the integral of ȳ.
  float x = 0.0F;
  float y = 0.0F;
  float z = 0.0F;
  // The spectrum of white, whose luminance is 1.
  float white = 0.0F;
};

// How many nodes the uplift's table has along each axis: what reaches the
// error include/umbra/spectrum/uplift.h states within about a megabyte.
inline constexpr std::size_t kUpliftResolution = 32;
// The polynomials of one of its three parts, one per largest channel.
inline constexpr std::size_t kUpliftPart =
    kUpliftResolution * kUpliftResolution * kUpliftResolution;

// The coefficients c₂, c₁ and c₀ of a polynomial.
using Coefficients = std::array<float, 3>;

// The tables, some 1.1 MiB.
struct SpectralTables {
  // The observer and the white, every kObserverStep from
  // kShortestWavelength.
  std::array<ObserverSample, kObserverSamples> observer{};
  // The uplift's polynomials, laid out as include/umbra/spectrum/uplift.h
  // reads them.
  std::array<Coefficients, 3 * kUpliftPart> polynomials{};
};
static_assert(std::is_trivially_copyable_v<SpectralTables>);

// Writes the tables the build computed into `tables`, in the memory of the
// device that reads them. Host code, run once per device before it renders;
// it neither allocates nor fails.
void InitializeSpectralTables(SpectralTables& tables);

}  // namespace umbra::spectrum

UMBRA_ASSUME_NONNULL_END
