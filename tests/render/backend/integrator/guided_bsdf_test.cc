// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of a bounce that draws from a BSDF and a guiding field together
// (include/umbra/render/backend/integrator/guided_bsdf.h). The tests check
// that:
// - where the field has nothing to say, the bounce is the BSDF's alone, to the
//   bit;
// - a BSDF with a delta lobe ignores the field;
// - the directions drawn follow the density of the mix, which adds up to 1
//   over the sphere, the draws lost under the surface included;
// - a direction under the surface is never followed, and the share of draws
//   lost there is the share of the field's lobe that lies there;
// - Guide draws from the field times the cosine with the normal on the side
//   that the path comes from.
//
// The regions of a field are written here, lobe by lobe. The whole paths that
// a guided bounce takes have their tests in indirect_light_test.cc.

#include "umbra/render/backend/integrator/guided_bsdf.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <optional>
#include <random>
#include <tuple>
#include <vector>

#include "chi_square.h"
#include "field_lobes.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"
#include "umbra/render/backend/integrator/path_throughput.h"
#include "umbra/render/backend/material/bsdf_sample.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"

namespace umbra::render::backend::integrator {
namespace {

using testing::LobeOf;
using Direction = base::math::Directionf<base::math::World>;
using Point = base::math::Pointf<base::math::World>;
using Vector = base::math::Vectorf<base::math::World>;
using Normal = base::math::Normalf<base::math::World>;
using Drawn = material::BsdfSample<base::math::World>;
using Lambert = material::Lambert<base::math::World>;
using testing::ChartPoint;

constexpr double kTurn = 2.0 * std::numbers::pi;

// The normal of every surface here.
const Normal kUp = Normal::Along({0.0F, 0.0F, 1.0F});

// The direction of `x`, `y` and `z`, scaled to length 1.
Direction Toward(float x, float y, float z) {
  return base::math::Normalized(Vector(x, y, z)).direction;
}

// The region of `lobes`, read at the origin.
guiding::ChosenRegion RegionOf(const std::vector<guiding::Lobe>& lobes) {
  return {lobes, Point(), Point(), guiding::Parallax::kFixed};
}

// A matte surface facing up, of albedo 0.5.
Lambert Matte() { return {spectrum::SampledSpectrum(0.5F), kUp}; }

// Toward where the path came from: above the surface, a little aslant.
const Direction kOutgoing = Toward(0.0F, 0.3F, 1.0F);

// Whether `actual` is `expected`, to the bit.
void ExpectSame(const std::optional<Drawn>& actual,
                const std::optional<Drawn>& expected) {
  ASSERT_EQ(actual.has_value(), expected.has_value());
  if (!expected.has_value()) {
    return;
  }
  EXPECT_EQ(actual->incoming.AsVector(), expected->incoming.AsVector());
  EXPECT_EQ(actual->value, expected->value);
  EXPECT_EQ(actual->cosine, expected->cosine);
  const auto lanes = [](const Drawn& sample) {
    return sample.density.Visit(
        [](const density::SpectralDensity<DirectionDensity>& drawn) {
          return drawn.Lanes();
        },
        [](density::Delta /*delta*/) {
          return std::array<DirectionDensity, 4>{};
        });
  };
  EXPECT_EQ(lanes(*actual), lanes(*expected));
}

// Where the field has nothing to say, the bounce draws as the BSDF does, with
// its density, to the bit. The case asks 1,000 directions of a matte surface,
// with strategies that would choose the field and the BSDF.
TEST(GuidedBsdfTest, IsTheBsdfWhereTheFieldHasNothing) {
  const Lambert bsdf = Matte();
  testing::SeededUniforms uniforms;
  for (int draw = 0; draw < 1000; ++draw) {
    const GuidedBsdf<Lambert> guided(bsdf, std::nullopt, uniforms.Next());
    const base::math::Point2f<base::math::UnitSquare> uniform =
        uniforms.NextPair();
    ExpectSame(guided.Sample(kOutgoing, uniform),
               bsdf.Sample(kOutgoing, uniform));
    const Direction incoming = Toward(uniform.x() - 0.5F, uniform.y(), 0.4F);
    EXPECT_EQ(guided.Density(incoming, kOutgoing).Lanes(),
              bsdf.Density(incoming, kOutgoing).Lanes());
  }
}

// A perfect mirror facing up: it sends light from one direction only, so its
// bounce has a delta, and no density.
class Mirror {
 public:
  [[nodiscard]] static spectrum::SampledSpectrum operator()(
      const Direction& /*incoming*/, const Direction& /*outgoing*/) {
    return {};
  }

  [[nodiscard]] static const Normal& normal() { return kUp; }

  [[nodiscard]] static constexpr bool HasDeltaLobe() { return true; }

  [[nodiscard]] static density::SpectralDensity<DirectionDensity> Density(
      const Direction& /*incoming*/, const Direction& /*outgoing*/) {
    return density::SpectralDensity(DirectionDensity());
  }

  [[nodiscard]] static std::optional<Drawn> Sample(
      const Direction& outgoing,
      const base::math::Point2f<base::math::UnitSquare>& /*uniform*/) {
    return Drawn{
        .incoming = Toward(-outgoing.x(), -outgoing.y(), outgoing.z()),
        .value = spectrum::SampledSpectrum(1.0F),
        .cosine = outgoing.z(),
        .density = density::Delta{},
    };
  }
};

// A BSDF with a delta lobe ignores the field: the bounce draws the mirror's
// direction, with its delta, even with a strategy that would choose the
// field.
TEST(GuidedBsdfTest, IsTheBsdfOfADeltaLobe) {
  const std::vector<guiding::Lobe> lobes = {
      LobeOf(Toward(1.0F, 0.0F, 1.0F), 20.0F, 1.0F)};
  const base::math::Point2f<base::math::UnitSquare> uniform(0.3F, 0.6F);
  for (const float strategy : {0.1F, 0.9F}) {
    const GuidedBsdf<Mirror> guided(Mirror(), RegionOf(lobes),
                                    base::quantity::UniformNumber(strategy));
    ExpectSame(guided.Sample(kOutgoing, uniform),
               Mirror::Sample(kOutgoing, uniform));
    EXPECT_EQ(guided.Density(kOutgoing, kOutgoing).Lanes(),
              Mirror::Density(kOutgoing, kOutgoing).Lanes());
  }
}

// The rectangle that the chi-square test cuts: cos θ from −1 to 1 and φ from 0
// to 2π, about the normal. A patch of it covers the solid angle of its area,
// so a density per steradian is one per unit of its area.
constexpr testing::SampledRectangle kSphere = {
    .min = {-1.0, 0.0},
    .max = {1.0, kTurn},
    .columns = 40,
    .rows = 40,
};

// The direction at `point` of the chart: cos θ along x and φ along y.
Direction DirectionAt(const ChartPoint& point) {
  const double ring = std::sqrt(std::max(0.0, 1.0 - (point.x() * point.x())));
  return Toward(static_cast<float>(ring * std::cos(point.y())),
                static_cast<float>(ring * std::sin(point.y())),
                static_cast<float>(point.x()));
}

// The point of the chart of `direction`.
ChartPoint ChartPointOf(const Direction& direction) {
  double angle = std::atan2(static_cast<double>(direction.y()),
                            static_cast<double>(direction.x()));
  if (angle < 0.0) {
    angle += kTurn;
  }
  return {static_cast<double>(direction.z()), angle};
}

// The directions drawn follow the density of the mix, which adds up to 1 over
// the sphere. The field's region has a lobe of κ 10 that leans into the
// surface, and an even one. A draw under the surface yields no direction. The
// test places each such draw at a point spread evenly over the half of the
// chart under the surface. So that half should hold s times the field's share
// under the surface, spread evenly, and the half above the mix's density.
TEST(GuidedBsdfTest, DrawsWithTheDensityOfTheMix) {
  const std::vector<guiding::Lobe> lobes = {
      LobeOf(Toward(1.0F, 0.0F, -0.5F), 10.0F, 0.6F),
      LobeOf(Toward(0.0F, 0.0F, 1.0F), 0.0F, 0.4F),
  };
  const guiding::ChosenRegion region = RegionOf(lobes);
  const Lambert bsdf = Matte();
  const auto mixed = [&](const ChartPoint& point) {
    const GuidedBsdf<Lambert> guided(bsdf, region,
                                     base::quantity::UniformNumber());
    return testing::InPolarCoordinates(
        std::get<0>(guided.Density(DirectionAt(point), kOutgoing).Lanes()));
  };
  EXPECT_TRUE(testing::IntegratesToOne(mixed, kSphere));
  const double under = testing::Integrate(
      [&](const ChartPoint& point) {
        return testing::InPolarCoordinates(region.Density(DirectionAt(point)));
      },
      kSphere.min, {0.0, kTurn});
  const auto density = [&](const ChartPoint& point) {
    return point.x() > 0.0 ? mixed(point)
                           : testing::ChartDensity(static_cast<float>(
                                 static_cast<double>(kGuidedShare.Value()) *
                                 under / kTurn));
  };
  std::mt19937 generator(5);
  std::uniform_real_distribution<float> uniform(0.0F, 1.0F);
  const auto sampler =
      [&](const base::math::Point2f<base::math::UnitSquare>& numbers) {
        // The distribution may round a float up to 1, which no uniform
        // number is. It then counts as the largest float below 1.
        const GuidedBsdf<Lambert> guided(
            bsdf, region,
            base::quantity::UniformNumber(
                std::fmin(uniform(generator),
                          base::quantity::kLargestUniformNumber.Value())));
        const std::optional<Drawn> sample = guided.Sample(kOutgoing, numbers);
        if (sample.has_value()) {
          return ChartPointOf(sample->incoming);
        }
        return ChartPoint(-static_cast<double>(uniform(generator)),
                          static_cast<double>(uniform(generator)) * kTurn);
      };
  EXPECT_TRUE(testing::FollowsDensity(sampler, density, kSphere, 400'000));
}

// A direction under the surface is never followed. The case is a field whose
// one lobe, of κ 5, points straight into the surface. Of 100,000 bounces, none
// goes into the surface. The share that draws nothing is s times the share of
// the lobe under the surface: (1 − e^(−κ)) / (1 − e^(−2κ)), 0.9933, so 0.4966.
// The binomial standard deviation of the share is 0.0016, and the test allows
// five of them.
TEST(GuidedBsdfTest, NeverFollowsADirectionUnderTheSurface) {
  constexpr float kKappa = 5.0F;
  const std::vector<guiding::Lobe> lobes = {
      LobeOf(Toward(0.0F, 0.0F, -1.0F), kKappa, 1.0F)};
  const guiding::ChosenRegion region = RegionOf(lobes);
  testing::SeededUniforms uniforms;
  constexpr int kBounces = 100'000;
  int lost = 0;
  for (int bounce = 0; bounce < kBounces; ++bounce) {
    const GuidedBsdf<Lambert> guided(Matte(), region, uniforms.Next());
    const std::optional<Drawn> sample =
        guided.Sample(kOutgoing, uniforms.NextPair());
    if (!sample.has_value()) {
      ++lost;
      continue;
    }
    EXPECT_GT(base::math::Cosine(kUp, sample->incoming), 0.0F);
  }
  const double kappa = static_cast<double>(kKappa);
  const double expected = static_cast<double>(kGuidedShare.Value()) *
                          -std::expm1(-kappa) / -std::expm1(-2.0 * kappa);
  const double deviation =
      std::sqrt(expected * (1.0 - expected) / static_cast<double>(kBounces));
  EXPECT_NEAR(static_cast<double>(lost) / kBounces, expected, 5.0 * deviation);
}

// The share of 100,000 bounces from `outgoing` that Guide draws under the
// surface, in a field of one region whose one lobe, of κ 5, points straight
// down.
double LostByGuide(const Direction& outgoing) {
  const std::vector<guiding::Lobe> lobes = {
      LobeOf(Toward(0.0F, 0.0F, -1.0F), 5.0F, 1.0F)};
  const std::array<guiding::Node, 1> nodes = {guiding::Node(0.0F, 0xc0000000U)};
  const std::array<guiding::Region, 1> regions = {guiding::Region{
      .pivot = Point(),
      .first_lobe = guiding::LobeIndex(0),
      .lobe_count = guiding::LobeCount(1),
      .first_neighbour = {},
      .neighbour_count = {},
  }};
  const guiding::GuidingField field{
      .bounds = base::math::Boxf<base::math::World>(Point(-1, -1, -1),
                                                    Point(1, 1, 1)),
      .nodes = nodes,
      .regions = regions,
      .neighbours = {},
      .lobes = lobes,
  };
  testing::SeededUniforms uniforms;
  constexpr int kBounces = 100'000;
  int lost = 0;
  for (int bounce = 0; bounce < kBounces; ++bounce) {
    const GuidedBsdf<Lambert> guided =
        Guide(Matte(), field, Point(), outgoing,
              {.region = uniforms.Next(), .strategy = uniforms.Next()});
    if (!guided.Sample(outgoing, uniforms.NextPair()).has_value()) {
      ++lost;
    }
  }
  return static_cast<double>(lost) / kBounces;
}

// Guide draws from the field times the cosine with the normal turned toward
// the path. The lobe of κ 5 straight down, times the lobe of κ 2.18853 that
// stands for the cosine (include/umbra/render/backend/guiding/chosen_region.h),
// is a lobe of κ 5 − 2.18853 = 2.81147, still straight down, for a path from
// above. A lobe of κ draws away from its mean, above the surface here, with
// the share e^(−κ) / (1 + e^(−κ)): the field loses s / (1 + e^(−2.81147)),
// 0.4717, under the surface, where the field alone would lose 0.4966. For a
// path from below, the normal turns down, and the lobe becomes one of κ 5 +
// 2.18853 = 7.18853: the field loses s e^(−7.18853) / (1 + e^(−7.18853)),
// 0.00038, above the surface, where the field alone would lose 0.0034. The
// test allows five binomial standard deviations.
TEST(GuidedBsdfTest, GuideDrawsFromTheFieldTimesTheCosine) {
  const double share = static_cast<double>(kGuidedShare.Value());
  for (const auto& [outgoing, kappa, toward_mean] :
       {std::tuple(kOutgoing, 2.81147, true),
        std::tuple(Toward(0.0F, 0.3F, -1.0F), 7.18853, false)}) {
    const double away = std::exp(-kappa) / (1.0 + std::exp(-kappa));
    const double expected = share * (toward_mean ? 1.0 - away : away);
    const double deviation = std::sqrt(expected * (1.0 - expected) / 100'000);
    EXPECT_NEAR(LostByGuide(outgoing), expected, 5.0 * deviation)
        << "from " << outgoing.z();
  }
}

}  // namespace
}  // namespace umbra::render::backend::integrator
