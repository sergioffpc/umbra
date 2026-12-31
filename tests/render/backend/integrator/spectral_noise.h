// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How far the color of a rendered pixel may lie from the color it should have,
// because of the few wavelengths that each path sees.
//
// The problem. A path sees a color at four wavelengths, drawn at random
// (include/umbra/render/backend/spectrum/wavelengths.h). The four are only a
// few points of the whole spectrum. So one path says that the color is redder
// than it is, and another that it is bluer. One sample gives X, Y and Z
// (include/umbra/base/colorimetry/colorimetry.h) that are a little off, and
// only the mean of many samples gives the color.
//
// How far one sample lies from the color. The standard deviation σ measures it.
// Take the difference of each possible sample from the mean, square it, average
// the squares, and take the root. For example, samples of 1 and 3, equally
// likely, have the mean 2 and the standard deviation 1. This file computes σ
// for a color, from every wavelength that a path may draw.
//
// How far the mean lies. The mean of N samples has a standard deviation of
// σ/√N. It almost always lies within a few times that distance. A test allows
// kDeviations times, 5 σ/√N. Chance passes that limit for about 6 values in 10
// million. The renderer's sampler spreads its samples more evenly than chance
// does, which only brings the mean closer.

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

// How many of its standard deviations a mean may lie from the right color.
inline constexpr double kDeviations = 5.0;

// The most that the uplift moves X, Y or Z from the color's own, for a color
// whose largest channel is 1. The uplift turns a color into a spectrum
// (include/umbra/render/backend/spectrum/uplift.h).
// tests/render/backend/spectrum/uplift_test.cc allows the uplift that error.
inline constexpr double kUpliftError = 0.01;

// A color, and how much one sample of it scatters, in X, Y and Z.
struct SpectralNoise {
  // The color's own XYZ. A pixel converges to it, but for kUpliftError.
  base::colorimetry::Xyz limit;
  // The standard deviations σ of one sample, in X, Y and Z.
  std::array<double, 3> deviations{};
};

// The SpectralNoise of `color`. `kind` says whether it is the color of a
// surface or of a light. The function goes through the wavelengths that a path
// may draw, a fraction of a nanometer apart. The eye's response changes little
// over such a step.
[[nodiscard]] SpectralNoise NoiseOf(const base::colorimetry::Color& color,
                                    spectrum::SpectralKind kind);

// How far channel `channel` of a pixel, X, Y or Z, may lie from the right
// color. The pixel is the mean of `samples` samples of the color that `noise`
// describes, and `largest` is the color's largest channel. The tolerance is
// kDeviations standard deviations of the mean, plus kUpliftError times
// `largest`, or times 1 when `largest` is smaller.
[[nodiscard]] double ToleranceOf(const SpectralNoise& noise,
                                 std::size_t channel, double largest,
                                 std::uint64_t samples);

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
