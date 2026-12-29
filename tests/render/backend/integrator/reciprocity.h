// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The test that a BSDF gives the same value when its two directions swap. This
// file owns reciprocity.
//
// Reciprocity. A BSDF says how much of the light that arrives from the
// direction ωᵢ a surface sends toward the direction ωₒ
// (include/umbra/render/frontend/delegate/material.h). Let a lamp stand on the
// left of a mirror or of a sheet of paper, and an eye on the right. Now swap
// the lamp and the eye. The eye sees the surface exactly as bright as before:
//
//     lamp ○         ◉ eye            eye ◉         ○ lamp
//           ╲       ▲                      ▲       ╱
//            ╲     ╱                        ╲     ╱
//             ▼   ╱                          ╲   ▼
//    ──────────●──────────          ──────────●──────────
//
// In symbols, f(ωᵢ, ωₒ) = f(ωₒ, ωᵢ). This is a law of physics, named after
// Helmholtz.
//
// Why a renderer needs it. Light goes from the lamps to the camera, and a path
// goes the other way, from the camera to the lamps
// (include/umbra/render/backend/integrator/indirect_light.h). So a path asks
// each BSDF about the light in reverse. If a BSDF gave another value in
// reverse, the image would depend on which end the path starts from. The BSDF
// could also send back more light than it receives in one of the two, though
// not in the other.
//
// The test. It draws many pairs of directions, evenly over the whole sphere,
// and compares f(ωᵢ, ωₒ) with f(ωₒ, ωᵢ). Pairs on one side of the surface check
// the light that it reflects, and pairs on two sides the light that goes
// through.
//
// The exception. Light that goes from one material into another, such as from
// air into glass, bends, and its radiance changes by the ratio of the squares
// of the two refractive indices, ηᵢ and ηₒ. The quantity that stays the same is
// then f(ωᵢ, ωₒ) / ηₒ² (Veach 1997, §5.2). A test of such a BSDF passes that
// quantity.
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

// How far apart f(ωᵢ, ωₒ) and f(ωₒ, ωᵢ) may lie, as a part of the larger.
// The tolerance covers the rounding of floats: with its directions swapped, a
// formula may add the same numbers in another order.
inline constexpr float kReciprocityTolerance = 1e-5F;

// How much farther apart the two values may lie, whatever their size. It
// covers values close to 0.
inline constexpr float kReciprocityFloor = 1e-7F;

namespace reciprocity_internal {

// A direction drawn evenly over the whole sphere, from two random numbers. Cut
// a sphere into slices of equal height: each slice has the same surface, which
// is Archimedes' hat-box theorem. So the height z is drawn evenly over [−1, 1],
// and so is the angle around the z axis over a full turn.
template <typename Space>
base::math::Directionf<Space> UniformDirection(SeededUniforms& uniforms) {
  const float z = 1.0F - (2.0F * uniforms.Next().Value());
  const float radius = std::sqrt(std::fmax(0.0F, 1.0F - (z * z)));
  const float angle =
      2.0F * std::numbers::pi_v<float> * uniforms.Next().Value();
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

// Whether `bsdf` gives the same value with its two directions swapped. The test
// calls bsdf(ωᵢ, ωₒ) with two directions of `Space`. It draws `pairs` pairs of
// directions evenly over the sphere, from SeededUniforms. The value is a float,
// or a range of floats compared one by one, such as one per wavelength of a
// path. A failure gives the first pair that disagrees.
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
