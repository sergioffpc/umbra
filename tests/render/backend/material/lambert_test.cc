// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests Lambert's BSDF, which says how a matte surface scatters light
// (include/umbra/render/backend/material/lambert.h). In the comments, ωᵢ is the
// direction that light arrives from, ωₒ the one it leaves to, f the BSDF, θ the
// angle between ωᵢ and the normal, and p the density that ωᵢ is drawn with. The
// tests check these properties:
//
// - The BSDF is reciprocal: swapping ωᵢ and ωₒ changes nothing. The test of
//   tests/render/backend/integrator/reciprocity.h draws random pairs of
//   directions, and compares both orders.
// - The BSDF sends back the share of the light that its albedo says. The test
//   adds up f cos θ over all directions above the surface. More than the albedo
//   would make light out of nothing, and less would lose some.
// - The BSDF lets no light through, from either side.
// - Sample draws its directions with the density that Density gives. A path
//   divides its light by that density, so a wrong one makes the image too
//   bright or too dark. The chi-square test of
//   tests/render/backend/integrator/chi_square.h sorts many draws into cells,
//   and compares the count of each cell with the count that the density
//   foretells.
// - Each drawn direction lies on the side of ωₒ, and carries the albedo:
//   f cos θ / p = ρ. The density that comes with it is the one that Density
//   gives.

#include "umbra/render/backend/material/lambert.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>

#include "chi_square.h"
#include "reciprocity.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

namespace umbra::render::backend::material {
namespace {

using Direction = base::math::Directionf<base::math::World>;

// A different albedo at each of the four wavelengths, from black to white.
constexpr std::array kReflectance = {0.0F, 0.18F, 0.6F, 1.0F};

// The BSDF of albedo kReflectance about `normal`, a vector of any length.
Lambert<base::math::World> BsdfAbout(
    const base::math::Vectorf<base::math::World>& normal) {
  return {
      spectrum::SampledSpectrum(kReflectance),
      base::math::Normalf<base::math::World>::Along(normal),
  };
}

// The BSDF is reciprocal: f(ωᵢ, ωₒ) = f(ωₒ, ωᵢ). The case is a normal off
// every axis, over random pairs of directions.
TEST(LambertTest, IsReciprocal) {
  const Lambert<base::math::World> bsdf = BsdfAbout({1.0F, 2.0F, -0.5F});
  EXPECT_TRUE(integrator::testing::IsReciprocal<base::math::World>(
      [&](const Direction& incoming, const Direction& outgoing) {
        return bsdf(incoming, outgoing).Lanes();
      }));
}

// The BSDF sends back its albedo at each wavelength. The case is the normal +Z
// and one outgoing direction. The test cuts the hemisphere above the surface
// into 256 flat rings, and adds up f cos θ times the size of each ring:
//
// - z, the height of a ring's middle, is the cosine of its directions.
// - On a sphere of radius 1, a ring of height Δz has the area 2π Δz, at any
//   height. That is its size in steradians.
// - f is the same all around a ring, so one direction stands for the ring.
//
// The sum is
//
//   Σ f z · 2π Δz,   Δz = 1/256
TEST(LambertTest, SendsBackItsAlbedo) {
  const Lambert<base::math::World> bsdf = BsdfAbout({0.0F, 0.0F, 1.0F});
  const Direction outgoing =
      base::math::Normalized(
          base::math::Vectorf<base::math::World>(1.0F, 0.0F, 0.3F))
          .direction;
  constexpr std::size_t kSteps = 256;
  std::array<double, 4> sums{};
  for (std::size_t step = 0; step < kSteps; ++step) {
    const float height = (static_cast<float>(step) + 0.5F) / kSteps;
    const Direction incoming =
        base::math::Normalized(
            base::math::Vectorf<base::math::World>(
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

// The BSDF lets no light through, and both sides reflect alike. The case is
// the normal +Z and then −Z. Light that arrives from one side and leaves to
// the other gives 0. Light that leaves to where it came from gives the same
// value, above 0, on either side.
TEST(LambertTest, LetsNoLightThrough) {
  const Direction above = Direction::FromUnit({0.0F, 0.0F, 1.0F});
  const spectrum::SampledSpectrum none;
  for (const float side : {1.0F, -1.0F}) {
    const Lambert<base::math::World> bsdf = BsdfAbout({0.0F, 0.0F, side});
    EXPECT_EQ(bsdf(above, -above), none);
    EXPECT_EQ(bsdf(-above, above), none);
    EXPECT_EQ(bsdf(above, above), bsdf(-above, -above));
    EXPECT_NE(bsdf(above, above), none);
  }
}

// Sample draws its directions with the density cos θ / π. The chi-square
// test checks this on each side of the surface:
//
// - the normal +Z, with ωₒ above it;
// - the normal −Z, with ωₒ below it, which takes the other branch of the
//   axes across the normal in base::math::AboutAxis.
//
// The chi-square test counts draws in the cells of a rectangle. So the test
// writes each direction as two numbers: cos θ, from 0 to 1, and φ, the angle
// around the normal, from 0 to 2π. Cells of equal area in that rectangle cover
// equal solid angles, so a density per steradian is also a density per unit of
// the rectangle's area.
TEST(LambertTest, DrawsFromItsDensity) {
  using integrator::testing::ChartDensity;
  using integrator::testing::ChartPoint;
  constexpr double kTurn = 2.0 * std::numbers::pi;
  for (const float side : {1.0F, -1.0F}) {
    SCOPED_TRACE(side);
    const Lambert<base::math::World> bsdf = BsdfAbout({0.0F, 0.0F, side});
    const Direction outgoing =
        base::math::Normalized(
            base::math::Vectorf<base::math::World>(0.3F, -0.2F, side))
            .direction;
    const auto sampler =
        [&](const base::math::Point2f<base::math::UnitSquare>& uniform) {
          const std::optional<BsdfSample<base::math::World>> sample =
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

// Each sample agrees with the BSDF and with Density. The case is 1000 draws
// for each of two outgoing directions, about a normal off every axis. Each
// drawn direction lies on the side of ωₒ. Its value is f, its density is
// what Density gives, and f cos θ / p is the albedo.
TEST(LambertTest, DrawsWhatItsDensityAndAlbedoSay) {
  const Lambert<base::math::World> bsdf = BsdfAbout({1.0F, 2.0F, -0.5F});
  integrator::testing::SeededUniforms uniforms;
  for (const Direction& outgoing : {
           base::math::Normalized(
               base::math::Vectorf<base::math::World>(1.0F, 0.0F, 0.0F))
               .direction,
           base::math::Normalized(
               base::math::Vectorf<base::math::World>(-0.5F, -1.0F, 0.1F))
               .direction,
       }) {
    for (int draw = 0; draw < 1000; ++draw) {
      const std::optional<BsdfSample<base::math::World>> sample =
          bsdf.Sample(outgoing, uniforms.NextPair());
      ASSERT_TRUE(sample.has_value());
      EXPECT_GT(base::math::Cosine(bsdf.normal(), sample->incoming) *
                    base::math::Cosine(bsdf.normal(), outgoing),
                0.0F);
      EXPECT_EQ(sample->value, bsdf(sample->incoming, outgoing));
      const float density = sample->density.Visit(
          [](const density::SpectralDensity<
              density::SolidAngleDensity<base::math::World>>& drawn) {
            return drawn.Mean().Value();
          },
          [](density::Delta /*delta*/) { return 0.0F; });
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

// Sample draws nothing for an ωₒ that lies along the surface, since ωₒ is then
// on neither side of it. Density is 0 on the side opposite ωₒ. The case is the
// normal +Z. Sample gets ωₒ along +X. Density gets ωᵢ = −Z and ωₒ = +Z.
TEST(LambertTest, DrawsNothingAlongTheSurface) {
  const Lambert<base::math::World> bsdf = BsdfAbout({0.0F, 0.0F, 1.0F});
  const Direction along = Direction::FromUnit({1.0F, 0.0F, 0.0F});
  EXPECT_FALSE(bsdf.Sample(along, {0.5F, 0.5F}).has_value());
  const Direction above = Direction::FromUnit({0.0F, 0.0F, 1.0F});
  EXPECT_EQ(bsdf.Density(-above, above).Mean(),
            density::SolidAngleDensity<base::math::World>());
}

}  // namespace
}  // namespace umbra::render::backend::material
