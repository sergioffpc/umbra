// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The light that geometry predicts for a matte surface under a light, and how
// far a render of it may lie from the prediction. The tests of direct light use
// both. This file owns the form factor.
//
// The form factor. A point of a matte surface looks up at a light. The bigger
// and closer the light, the more of the view it fills, and the more light the
// surface gets. The form factor F is the share of the view that the light
// fills, from 0 to 1, where a part of the view counts less the more slanted it
// is (include/umbra/render/backend/integrator/direct_light.h). A surface that
// sends back all the light it gets, under a light of luminance L, then sends
// back L · F. For example, a sphere of radius 1 m whose center is 3 m straight
// above has F = 1²/3² = 1/9. If it shines with 9 nits, the surface looks 1 nit
// bright. F follows from the shapes alone, and for a few shapes there is an
// exact formula.
//
// The tolerance. A renderer finds F as the mean of N random samples, so its
// answer is a little off. The test has to allow for what chance explains, and
// no more. Four steps give that number:
//
// 1. One sample X lies between 0 and a largest value B, which the geometry
//    gives. With A the light's area, d the distance, θ and θ' the angles
//    between the line to the light and the two normals, and P the probability
//    of choosing that light, B is the largest value over the light of
//
//   cos θ cos θ' A / (π d² P)
//
// 2. The variance says how much the samples scatter: it is the mean of X²,
//    minus the square of the mean of X. X is at most B, so X² is at most B · X,
//    and the mean of X² is at most F B. So the variance is at most F B − F².
//
// 3. A sample sees the light at a few wavelengths only, which scatters it more.
//    That multiplies the sample by a random number of mean 1 and of standard
//    deviation s (tests/render/backend/integrator/spectral_noise.h). The
//    variance is then at most (1 + s²) F B − F².
//
// 4. The mean of N samples scatters less than one sample does. Its standard
//    deviation, how far it typically lies from F, is √(variance / N). It lies
//    within five times that distance, except about once in 10⁶ runs.
//
// So the tolerance is 5 √(variance / N). The rounding of floats adds
// kLightRounding of F.

#pragma once

#include <cmath>
#include <numbers>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The rounding that a mean of direct light may carry, as a part of itself. The
// tables that turn the light's color into a spectrum round by as much.
inline constexpr double kLightRounding = 2e-4;

// The form factor of a rect, seen from the point right below one of its
// corners, on a surface parallel to the rect. The rect's sides are `x` and
// `y` times as long as its distance.
[[nodiscard]] inline double FactorOfRectCorner(double x, double y) {
  const double across = std::sqrt(1.0 + (x * x));
  const double along = std::sqrt(1.0 + (y * y));
  return ((x / across * std::atan(y / across)) +
          (y / along * std::atan(x / along))) /
         (2.0 * std::numbers::pi);
}

// The samples that estimate a form factor.
struct FactorSamples {
  // B: the largest value one sample may take.
  double largest = 0.0;
  // s: how much the wavelengths scatter one sample. It is a standard
  // deviation, as a part of the mean.
  double spectral_deviation = 0.0;
  // N: how many samples the mean holds.
  double count = 0.0;
};

// How far the mean of `samples` may lie from the form factor `factor`: five
// standard deviations of the mean, plus kLightRounding of `factor`.
[[nodiscard]] inline double FactorTolerance(double factor,
                                            const FactorSamples& samples) {
  const double spread =
      1.0 + (samples.spectral_deviation * samples.spectral_deviation);
  const double variance =
      (spread * factor * samples.largest) - (factor * factor);
  return (5.0 * std::sqrt(variance / samples.count)) +
         (kLightRounding * factor);
}

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
