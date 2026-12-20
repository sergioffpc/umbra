// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that a BSDF is reciprocal: f(ωᵢ, ωₒ) = f(ωₒ, ωᵢ). The light
// scattered from ωᵢ toward ωₒ equals the light scattered from ωₒ toward ωᵢ.
// A BSDF says how a surface scatters light
// (include/umbra/render/backend/material/bsdf_sample.h).
//
// Why it holds. Helmholtz reciprocity is a law of the physics of
// reflection. A physically based BSDF satisfies it, and light transport
// relies on it. A path tracer follows light backward, from the camera
// toward the lights. So it evaluates each BSDF with its arguments in the
// order opposite to the light's.
//
// A BSDF that is not reciprocal renders a different image traced from the
// camera than traced from the lights. Bidirectional methods then disagree
// with unidirectional ones. Energy that one direction conserves, the other
// may not.
//
// The test evaluates a BSDF on pairs of directions drawn over the whole
// sphere. So it covers reflection and transmission alike. It compares each
// value with the value for the swapped arguments.
//
// Transmission between media of different refractive indices ηᵢ and ηₒ is
// the one exception. The radiance a BTDF carries scales by the ratio of the
// squared indices. The reciprocal quantity is then f(ωᵢ, ωₒ) / ηₒ²
// (Veach 1997, §5.2). A test of a refractive BTDF passes that quantity.
//
// Sources:
// - Hermann von Helmholtz, "Handbuch der physiologischen Optik", 1867;
//   the reciprocity principle.
// - Eric Veach, "Robust Monte Carlo Methods for Light Transport
//   Simulation", PhD thesis, Stanford University, 1997, chapters 5 and 6;
//   reciprocity of BSDFs, and the adjoint BSDF of refraction.

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <ranges>
#include <type_traits>

#include "seeded_uniforms.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/values.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::integrator::testing {

// The direction pairs IsReciprocal evaluates by default.
inline constexpr std::size_t kDirectionPairs = 10000;

// How far apart f(ωᵢ, ωₒ) and f(ωₒ, ωᵢ) may lie, relative to the larger.
// The tolerance covers the rounding of a float BSDF's arithmetic. A
// reciprocal formula may do that arithmetic in another order once its
// arguments swap.
inline constexpr float kReciprocityTolerance = 1e-5F;

// How far apart the two values may lie absolutely, for values close to 0.
inline constexpr float kReciprocityFloor = 1e-7F;

namespace reciprocity_internal {

// A direction uniform over the unit sphere, from two uniforms. By
// Archimedes' hat-box theorem, z is uniform in [−1, 1]. The angle around z
// is uniform too.
template <typename Space>
base::math::Directionf<Space> UniformDirection(SeededUniforms& uniforms) {
  const float z = 1.0F - (2.0F * uniforms.Next());
  const float radius = std::sqrt(std::fmax(0.0F, 1.0F - (z * z)));
  const float angle = 2.0F * std::numbers::pi_v<float> * uniforms.Next();
  return base::math::Normalized(
             base::math::Vectorf<Space>(radius * std::cos(angle),
                                        radius * std::sin(angle), z))
      .direction;
}

// Whether `forward` and `backward` agree within the tolerances.
inline bool Agree(float forward, float backward) {
  const float scale = std::fmax(std::fabs(forward), std::fabs(backward));
  return std::fabs(forward - backward) <=
         (kReciprocityTolerance * scale) + kReciprocityFloor;
}

}  // namespace reciprocity_internal

// Whether `bsdf` gives the same value with its arguments swapped. The test
// calls bsdf(ωᵢ, ωₒ) with two directions of `Space`. It draws `pairs`
// pairs of directions uniform over the sphere, from SeededUniforms. The
// value is a float, or a range of floats compared one by one, such as one
// per wavelength of a path. A failure gives the first pair that disagrees.
template <typename Space, typename Bsdf>
[[nodiscard]] ::testing::AssertionResult IsReciprocal(
    const Bsdf& bsdf, std::size_t pairs = kDirectionPairs) {
  using reciprocity_internal::Agree;
  using reciprocity_internal::UniformDirection;
  SeededUniforms uniforms;
  for (std::size_t pair = 0; pair < pairs; ++pair) {
    const base::math::Directionf<Space> incoming =
        UniformDirection<Space>(uniforms);
    const base::math::Directionf<Space> outgoing =
        UniformDirection<Space>(uniforms);
    const auto forward = bsdf(incoming, outgoing);
    const auto backward = bsdf(outgoing, incoming);
    bool agree = true;
    if constexpr (std::is_arithmetic_v<
                      std::remove_cvref_t<decltype(forward)>>) {
      agree = Agree(forward, backward);
    } else {
      agree = std::ranges::equal(forward, backward, Agree);
    }
    if (!agree) {
      return ::testing::AssertionFailure()
             << "pair " << pair
             << ": f(ωᵢ, ωₒ) differs from f(ωₒ, ωᵢ) for ωᵢ = (" << incoming.x()
             << ", " << incoming.y() << ", " << incoming.z() << ") and ωₒ = ("
             << outgoing.x() << ", " << outgoing.y() << ", " << outgoing.z()
             << ")";
    }
  }
  return ::testing::AssertionSuccess();
}

}  // namespace umbra::render::backend::integrator::testing

UMBRA_ASSUME_NONNULL_END
