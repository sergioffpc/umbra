// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the reciprocity test itself (see reciprocity.h), on BSDFs whose
// answer is known, since umbra has none yet: the Lambertian BSDF and a
// normalized Phong lobe are reciprocal, and pass, for one value or one per
// wavelength; a lobe weighted by the cosine of one of its directions alone
// is not, and fails.
//
// Source:
// - Eric P. Lafortune and Yves D. Willems, "Using the Modified Phong
//   Reflectance Model for Physically Based Rendering", Report CW 197,
//   Department of Computer Science, KU Leuven, 1994; the normalized,
//   reciprocal Phong lobe.

#include "reciprocity.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::integrator::testing {
namespace {

using Direction = math::Directionf<math::World>;

// The surface's normal, +Z.
const Direction kNormal =
    Direction::FromUnit(math::Vectorf<math::World>(0.0F, 0.0F, 1.0F));

// The cosine of a direction with the surface's normal.
float CosTheta(const Direction& direction) {
  return math::Cosine(direction, kNormal);
}

// Lambertian reflection of albedo 1: 1/π for two directions above the
// surface, 0 otherwise.
float Lambertian(const Direction& incoming, const Direction& outgoing) {
  return CosTheta(incoming) > 0.0F && CosTheta(outgoing) > 0.0F
             ? std::numbers::inv_pi_v<float>
             : 0.0F;
}

// The normalized Phong lobe of exponent 20 around the mirror direction of
// `incoming`, (n + 2)/(2π) cosⁿ α: symmetric in its directions, since the
// angle α between the mirror of one and the other is the same both ways.
float Phong(const Direction& incoming, const Direction& outgoing) {
  constexpr float kExponent = 20.0F;
  if (CosTheta(incoming) <= 0.0F || CosTheta(outgoing) <= 0.0F) {
    return 0.0F;
  }
  // The mirror of `incoming` about the normal, of unit length as it is.
  const Direction mirror = Direction::FromUnit(
      math::Vectorf<math::World>(-incoming.x(), -incoming.y(), incoming.z()));
  const float alignment = math::Cosine(mirror, outgoing);
  return (kExponent + 2.0F) / (2.0F * std::numbers::pi_v<float>)*std::pow(
                                  std::fmax(alignment, 0.0F), kExponent);
}

TEST(IsReciprocalTest, PassesTheLambertianBsdf) {
  EXPECT_TRUE(IsReciprocal<math::World>(Lambertian));
}

TEST(IsReciprocalTest, PassesAPhongLobe) {
  EXPECT_TRUE(IsReciprocal<math::World>(Phong));
}

// A value per wavelength is compared wavelength by wavelength.
TEST(IsReciprocalTest, PassesASpectralBsdf) {
  const auto spectral = [](const Direction& incoming,
                           const Direction& outgoing) {
    const float value = Lambertian(incoming, outgoing);
    return std::array{0.9F * value, 0.5F * value, 0.2F * value, value};
  };
  EXPECT_TRUE(IsReciprocal<math::World>(spectral));
}

// A Lambertian lobe weighted by cos θᵢ alone: the mistake of folding the
// cosine of the rendering equation into the BSDF on one side only.
TEST(IsReciprocalTest, FailsALobeOfOneCosine) {
  const auto one_sided = [](const Direction& incoming,
                            const Direction& outgoing) {
    return Lambertian(incoming, outgoing) * std::fmax(CosTheta(incoming), 0.0F);
  };
  EXPECT_FALSE(IsReciprocal<math::World>(one_sided));
}

// One wavelength out of four that is not reciprocal fails the whole BSDF.
TEST(IsReciprocalTest, FailsWhenOneWavelengthIsNot) {
  const auto spectral = [](const Direction& incoming,
                           const Direction& outgoing) {
    const float value = Lambertian(incoming, outgoing);
    return std::array{value, value, value,
                      value * std::fmax(CosTheta(incoming), 0.0F)};
  };
  EXPECT_FALSE(IsReciprocal<math::World>(spectral));
}

}  // namespace
}  // namespace umbra::integrator::testing
