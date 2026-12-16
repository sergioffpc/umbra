// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the fallback material's BSDF (see include/umbra/material/lambert.h).
//
// - It is reciprocal: swapping the two directions changes nothing. The test of
//   tests/integrator/reciprocity.h draws random pairs of directions.
// - It sends back the part of the light that its albedo says, and no more. The
//   test adds up f cos θ over the hemisphere.
// - It lets no light through, from either side.

#include "umbra/material/lambert.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

#include "reciprocity.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/sampled_spectrum.h"

namespace umbra::material {
namespace {

using Direction = math::Directionf<math::World>;

// An albedo of its own at each wavelength, from black to white.
constexpr std::array kReflectance = {0.0F, 0.18F, 0.6F, 1.0F};

// The BSDF of kReflectance about `normal`.
Lambert<math::World> BsdfAbout(const math::Vectorf<math::World>& normal) {
  return {
      spectrum::SampledSpectrum(kReflectance),
      math::Normalf<math::World>::Along(normal),
  };
}

TEST(LambertTest, IsReciprocal) {
  const Lambert<math::World> bsdf = BsdfAbout({1.0F, 2.0F, -0.5F});
  EXPECT_TRUE(integrator::testing::IsReciprocal<math::World>(
      [&](const Direction& incoming, const Direction& outgoing) {
        return bsdf(incoming, outgoing).Lanes();
      }));
}

// ∫ f cos θ dω = Σ f z Δz Δφ over the hemisphere, z = cos θ.
TEST(LambertTest, SendsBackItsAlbedo) {
  const Lambert<math::World> bsdf = BsdfAbout({0.0F, 0.0F, 1.0F});
  const Direction outgoing =
      math::Normalized(math::Vectorf<math::World>(1.0F, 0.0F, 0.3F)).direction;
  constexpr std::size_t kSteps = 256;
  std::array<double, 4> sums{};
  for (std::size_t step = 0; step < kSteps; ++step) {
    const float height = (static_cast<float>(step) + 0.5F) / kSteps;
    const Direction incoming =
        math::Normalized(math::Vectorf<math::World>(
                             0.0F, std::sqrt(1.0F - (height * height)), height))
            .direction;
    const auto lanes = bsdf(incoming, outgoing).Lanes();
    for (std::size_t lane = 0; lane < sums.size(); ++lane) {
      sums.at(lane) += static_cast<double>(lanes.at(lane) * height) * 2.0 *
                       std::numbers::pi / static_cast<double>(kSteps);
    }
  }
  for (std::size_t lane = 0; lane < sums.size(); ++lane) {
    EXPECT_NEAR(sums.at(lane), static_cast<double>(kReflectance.at(lane)),
                1e-5);
  }
}

TEST(LambertTest, LetsNoLightThrough) {
  const Direction above = Direction::FromUnit({0.0F, 0.0F, 1.0F});
  const spectrum::SampledSpectrum none;
  for (const float side : {1.0F, -1.0F}) {
    const Lambert<math::World> bsdf = BsdfAbout({0.0F, 0.0F, side});
    EXPECT_EQ(bsdf(above, -above), none);
    EXPECT_EQ(bsdf(-above, above), none);
    EXPECT_EQ(bsdf(above, above), bsdf(-above, -above));
    EXPECT_NE(bsdf(above, above), none);
  }
}

}  // namespace
}  // namespace umbra::material
