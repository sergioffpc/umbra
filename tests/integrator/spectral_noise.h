// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far the color of a pixel may lie from the one it converges to. A path
// sees a color at four wavelengths drawn at random
// (include/umbra/spectrum/wavelengths.h), so one sample gives an XYZ of its
// own, whose mean over the wavelengths is the color's and whose standard
// deviation σ depends on the color. The mean of N independent samples lies
// within kDeviations·σ/√N of it but for a chance of 6·10⁻⁷ per value; the
// sampler's samples are stratified, which only brings them closer. A test
// derives its tolerance from that: σ is computed here, not measured.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"
#include "umbra/spectrum/uplift.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// The standard deviations a mean may lie from its limit.
inline constexpr double kDeviations = 5.0;

// The most the uplift of a color whose largest channel is 1 moves its X, Y or
// Z from the color's own: the error tests/spectrum/uplift_test.cc allows it.
inline constexpr double kUpliftError = 0.01;

// What the placeholder integrator makes of one color, of X, Y and Z.
struct SpectralNoise {
  // The color's own XYZ, which a pixel converges to but for kUpliftError.
  device::Xyz limit;
  // The standard deviations of one sample.
  std::array<double, 3> deviations{};
};

// That of `color`, of `kind`: its deviations are integrals over the hero
// wavelength, taken by the midpoint rule at points a fraction of a nanometer
// apart, far below the width of the observer's curves.
[[nodiscard]] SpectralNoise NoiseOf(const device::Color& color,
                                    spectrum::SpectralKind kind);

// How far channel `channel` of the mean of `samples` samples of the color
// `noise` describes, of largest channel `largest`, may lie from its limit.
[[nodiscard]] double ToleranceOf(const SpectralNoise& noise,
                                 std::size_t channel, double largest,
                                 std::uint64_t samples);

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
