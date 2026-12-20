// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far the color of a pixel may lie from the color it converges to. A
// path sees a color at four wavelengths drawn at random
// (include/umbra/render/backend/spectrum/wavelengths.h). So one sample gives an
// XYZ of its own. The mean of that XYZ over the wavelengths is the color's XYZ.
// Its standard deviation σ depends on the color.
//
// The mean of N independent samples lies within kDeviations·σ/√N of the
// color's XYZ, but for a chance of 6·10⁻⁷ per value. The sampler's samples
// are stratified, which only brings the mean closer. A test derives its
// tolerance from that bound. This file computes σ, rather than measure it.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/uplift.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// How many standard deviations a mean may lie from its limit.
inline constexpr double kDeviations = 5.0;

// The most that the uplift moves X, Y or Z from the color's own, for a
// color whose largest channel is 1.
// tests/render/backend/spectrum/uplift_test.cc allows the uplift that error.
inline constexpr double kUpliftError = 0.01;

// What a path makes of one color seen at four wavelengths, in X, Y and Z.
struct SpectralNoise {
  // The color's own XYZ. A pixel converges to it, but for kUpliftError.
  base::colorimetry::Xyz limit;
  // The standard deviations σ of one sample, in X, Y and Z.
  std::array<double, 3> deviations{};
};

// The SpectralNoise of `color`, of `kind`. Its deviations are integrals
// over the hero wavelength. The midpoint rule takes them at points a
// fraction of a nanometer apart, far below the width of the observer's
// curves.
[[nodiscard]] SpectralNoise NoiseOf(const base::colorimetry::Color& color,
                                    spectrum::SpectralKind kind);

// How far channel `channel` of a pixel's mean may lie from its limit. The
// mean is of `samples` samples of the color that `noise` describes, and
// `largest` is the color's largest channel. The tolerance is kDeviations
// standard deviations of the mean, plus kUpliftError scaled by `largest`,
// or by 1 when `largest` is smaller.
[[nodiscard]] double ToleranceOf(const SpectralNoise& noise,
                                 std::size_t channel, double largest,
                                 std::uint64_t samples);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
