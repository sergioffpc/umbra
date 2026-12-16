// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light that geometry predicts for a matte surface under a light, and how
// far a render may lie from it: for the tests of direct light.
//
// The form factor. A matte surface of albedo 1, lit by a light of luminance L,
// sends back L · F. The form factor F is the part of the light sent out by the
// surface that would reach the lamp. It depends on the geometry alone.
//
// The tolerance. A renderer estimates F by a mean of samples. One sample X lies
// between 0 and some largest value B. The geometry gives B: the largest
// cos θ cos θ' A / (π d² P) over the light, with A its area, d the distance, θ
// and θ' the angles to the two normals, and P the probability of choosing that
// light. Such an X has E[X²] ≤ F B.
//
// A sample also shows the light at a few wavelengths only. That multiplies it
// by an independent number of mean 1 and standard deviation s
// (tests/integrator/spectral_noise.h). So the variance of a sample is at most
// (1 + s²) F B − F². The mean of N samples lies within five standard
// deviations, 5 √(variance / N), except about once in 10⁶ runs. Float rounding
// adds kRounding of F.

#pragma once

#include <cmath>
#include <numbers>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::integrator::testing {

// The relative rounding a mean of direct light may carry. The tables of the
// white that the light is uplifted by add as much.
inline constexpr double kLightRounding = 2e-4;

// The form factor of a rect, from a point of a surface parallel to it that lies
// right below one of its corners. The rect is `x` by `y` times as large as its
// distance.
[[nodiscard]] inline double FactorOfRectCorner(double x, double y) {
  const double across = std::sqrt(1.0 + (x * x));
  const double along = std::sqrt(1.0 + (y * y));
  return ((x / across * std::atan(y / across)) +
          (y / along * std::atan(x / along))) /
         (2.0 * std::numbers::pi);
}

// The samples of a form factor: the most one of them may be, the standard
// deviation that their wavelengths add, and how many there are.
struct FactorSamples {
  double largest = 0.0;
  double spectral_deviation = 0.0;
  double count = 0.0;
};

// How far the mean of `samples` may lie from the form factor `factor`.
[[nodiscard]] inline double FactorTolerance(double factor,
                                            const FactorSamples& samples) {
  const double spread =
      1.0 + (samples.spectral_deviation * samples.spectral_deviation);
  const double variance =
      (spread * factor * samples.largest) - (factor * factor);
  return (5.0 * std::sqrt(variance / samples.count)) +
         (kLightRounding * factor);
}

}  // namespace umbra::integrator::testing

UMBRA_ASSUME_NONNULL_END
