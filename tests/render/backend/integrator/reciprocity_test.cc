// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the reciprocity test itself (see reciprocity.h). They run it on
// BSDFs written here, whose answer is known:
//
// - A matte surface and a Phong lobe are reciprocal, and pass. A Phong lobe is
//   a simple model of a glossy surface. It sends most light near the mirror
//   direction. They pass with one value, and with one per wavelength.
// - A BSDF multiplied by the cosine of one of its two directions alone is not
//   reciprocal, and fails.
//
// Source:
// - Eric P. Lafortune and Yves D. Willems, "Using the Modified Phong
//   Reflectance Model for Physically Based Rendering", Report CW 197,
//   Department of Computer Science, KU Leuven, 1994. It gives the
//   normalized, reciprocal Phong lobe.

#include "reciprocity.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

namespace umbra::render::backend::integrator::testing {
namespace {

using Direction = base::math::Directionf<base::math::World>;

// The surface's normal, +Z.
const Direction kNormal = Direction::FromUnit(
    base::math::Vectorf<base::math::World>(0.0F, 0.0F, 1.0F));

// The cosine of a direction with the surface's normal.
float CosTheta(const Direction& direction) {
  return base::math::Cosine(direction, kNormal);
}

// The BSDF of a matte surface that sends back all the light
// (include/umbra/render/backend/material/lambert.h). It is 1/π for two
// directions above the surface, and 0 otherwise.
float Lambertian(const Direction& incoming, const Direction& outgoing) {
  return CosTheta(incoming) > 0.0F && CosTheta(outgoing) > 0.0F
             ? std::numbers::inv_pi_v<float>
             : 0.0F;
}

// A Phong lobe around the mirror direction of `incoming`. The mirror direction
// is where a perfect mirror would send the light. The value falls as
// `outgoing` turns away from it by the angle α, and the exponent n = 20 makes
// it fall fast:
//
//   (n + 2)/(2π) cosⁿ α
//
// The angle α is the same when the two directions swap, so the lobe is
// reciprocal.
float Phong(const Direction& incoming, const Direction& outgoing) {
  constexpr float kExponent = 20.0F;
  if (CosTheta(incoming) <= 0.0F || CosTheta(outgoing) <= 0.0F) {
    return 0.0F;
  }
  // The mirror of `incoming` about the normal. It has unit length, as
  // `incoming` has.
  const Direction mirror =
      Direction::FromUnit(base::math::Vectorf<base::math::World>(
          -incoming.x(), -incoming.y(), incoming.z()));
  const float alignment = base::math::Cosine(mirror, outgoing);
  return (kExponent + 2.0F) / (2.0F * std::numbers::pi_v<float>)*std::pow(
                                  std::fmax(alignment, 0.0F), kExponent);
}

// The test passes a reciprocal BSDF. The case is a matte surface, which has
// the same value for every pair of directions above it.
TEST(IsReciprocalTest, PassesTheLambertianBsdf) {
  EXPECT_TRUE(IsReciprocal<base::math::World>(Lambertian));
}

// The test passes a reciprocal BSDF whose value changes sharply from one
// direction to the next. The case is the Phong lobe of exponent 20.
TEST(IsReciprocalTest, PassesAPhongLobe) {
  EXPECT_TRUE(IsReciprocal<base::math::World>(Phong));
}

// The test compares a value per wavelength, wavelength by wavelength. The
// case is a matte surface with another albedo at each of four wavelengths.
TEST(IsReciprocalTest, PassesASpectralBsdf) {
  const auto spectral = [](const Direction& incoming,
                           const Direction& outgoing) {
    const float value = Lambertian(incoming, outgoing);
    return std::array{0.9F * value, 0.5F * value, 0.2F * value, value};
  };
  EXPECT_TRUE(IsReciprocal<base::math::World>(spectral));
}

// The test fails a BSDF that depends on one of its directions alone. The case
// is a matte surface times cos θᵢ. It is an easy mistake to make: the cosine
// factor belongs to the rendering equation, and not to the BSDF.
TEST(IsReciprocalTest, FailsALobeOfOneCosine) {
  const auto one_sided = [](const Direction& incoming,
                            const Direction& outgoing) {
    return Lambertian(incoming, outgoing) * std::fmax(CosTheta(incoming), 0.0F);
  };
  EXPECT_FALSE(IsReciprocal<base::math::World>(one_sided));
}

// One wavelength out of four that is not reciprocal fails the whole BSDF. In
// the case, only the fourth wavelength is multiplied by cos θᵢ.
TEST(IsReciprocalTest, FailsWhenOneWavelengthIsNot) {
  const auto spectral = [](const Direction& incoming,
                           const Direction& outgoing) {
    const float value = Lambertian(incoming, outgoing);
    return std::array{value, value, value,
                      value * std::fmax(CosTheta(incoming), 0.0F)};
  };
  EXPECT_FALSE(IsReciprocal<base::math::World>(spectral));
}

}  // namespace
}  // namespace umbra::render::backend::integrator::testing
