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
// - It draws its directions from the density it claims: the chi-square test of
//   tests/integrator/chi_square.h, charted by (cos θ, φ) about the normal, on
//   either side of the surface.
// - Each drawn direction lies on the side of the outgoing one, carries the
//   albedo, f cos θ / p = ρ, and has the density that Density gives it.

#include "umbra/material/lambert.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>

#include "chi_square.h"
#include "reciprocity.h"
#include "seeded_uniforms.h"
#include "umbra/math/direction.h"
#include "umbra/math/plane.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"
#include "umbra/sampling/density.h"
#include "umbra/sampling/spectral_density.h"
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

// Each side of the surface: the normal +Z with ωₒ above it, and the normal −Z
// with ωₒ below it, the other branch of the basis across the normal. The chart
// is (cos θ, φ) about the side of ωₒ, where the density per steradian is also
// one per unit of the chart's area.
TEST(LambertTest, DrawsFromItsDensity) {
  using integrator::testing::ChartDensity;
  using integrator::testing::ChartPoint;
  constexpr double kTurn = 2.0 * std::numbers::pi;
  for (const float side : {1.0F, -1.0F}) {
    SCOPED_TRACE(side);
    const Lambert<math::World> bsdf = BsdfAbout({0.0F, 0.0F, side});
    const Direction outgoing =
        math::Normalized(math::Vectorf<math::World>(0.3F, -0.2F, side))
            .direction;
    const auto sampler = [&](const math::Point2f<math::UnitSquare>& uniform) {
      const std::optional<BsdfSample<math::World>> sample =
          bsdf.Sample(outgoing, uniform);
      if (!sample.has_value()) {
        return ChartPoint(-1.0, 0.0);
      }
      const Direction& incoming = sample->incoming;
      double angle = std::atan2(static_cast<double>(side * incoming.y()),
                                static_cast<double>(incoming.x()));
      if (angle < 0.0) {
        angle += kTurn;
      }
      return ChartPoint(static_cast<double>(side * incoming.z()), angle);
    };
    const auto density = [](const ChartPoint& point) {
      return ChartDensity(static_cast<float>(point.x() * std::numbers::inv_pi));
    };
    EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density,
                                                    {
                                                        .min = {0.0, 0.0},
                                                        .max = {1.0, kTurn},
                                                        .columns = 20,
                                                        .rows = 20,
                                                    },
                                                    200000));
  }
}

TEST(LambertTest, DrawsWhatItsDensityAndAlbedoSay) {
  const Lambert<math::World> bsdf = BsdfAbout({1.0F, 2.0F, -0.5F});
  integrator::testing::SeededUniforms uniforms;
  for (const Direction& outgoing : {
           math::Normalized(math::Vectorf<math::World>(1.0F, 0.0F, 0.0F))
               .direction,
           math::Normalized(math::Vectorf<math::World>(-0.5F, -1.0F, 0.1F))
               .direction,
       }) {
    for (int draw = 0; draw < 1000; ++draw) {
      const std::optional<BsdfSample<math::World>> sample =
          bsdf.Sample(outgoing, uniforms.NextPair());
      ASSERT_TRUE(sample.has_value());
      EXPECT_GT(math::Cosine(bsdf.normal(), sample->incoming) *
                    math::Cosine(bsdf.normal(), outgoing),
                0.0F);
      EXPECT_EQ(sample->value, bsdf(sample->incoming, outgoing));
      const float density = sample->density.Visit(
          [](const sampling::SpectralDensity<
              sampling::SolidAngleDensity<math::World>>& drawn) {
            return drawn.Mean().Value();
          },
          [](sampling::Delta /*delta*/) { return 0.0F; });
      EXPECT_FLOAT_EQ(density,
                      bsdf.Density(sample->incoming, outgoing).Mean().Value());
      // f cos θ / p is the albedo, at each wavelength.
      for (std::size_t lane = 0; lane < kReflectance.size(); ++lane) {
        EXPECT_NEAR(sample->value.Lanes().at(lane) * sample->cosine / density,
                    kReflectance.at(lane), 1e-5F);
      }
    }
  }
}

// A direction in the surface has no side to draw on, and the other side has no
// density.
TEST(LambertTest, DrawsNothingAlongTheSurface) {
  const Lambert<math::World> bsdf = BsdfAbout({0.0F, 0.0F, 1.0F});
  const Direction along = Direction::FromUnit({1.0F, 0.0F, 0.0F});
  EXPECT_FALSE(bsdf.Sample(along, {0.5F, 0.5F}).has_value());
  const Direction above = Direction::FromUnit({0.0F, 0.0F, 1.0F});
  EXPECT_EQ(bsdf.Density(-above, above).Mean(),
            sampling::SolidAngleDensity<math::World>());
}

}  // namespace
}  // namespace umbra::material
