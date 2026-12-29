// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of one light sample, drawn among all the lights for a point (see
// include/umbra/render/backend/light/light_sampling.h).
//
// The density returned must be the one the direction is drawn with. That holds
// only if the density includes the choice of the light, the light's transform
// and the change to a solid angle. The tests check it in these ways:
//
// - A rect that its transform stretches and tilts. The test computes where
//   each direction meets the rect's plane from the geometry alone. The points
//   there must fall evenly over the rect, by the chi-square test of
//   tests/render/backend/integrator/chi_square.h. The rect has 1 m², so the
//   density must be the area that one steradian covers there.
// - Two lights of different brightness. The density must hold the probability
//   of each.
// - A light seen edge on, one that its transform flattens, and one at the
//   shaded point. Each could divide by zero, and must give no light instead.
//
// DensityOf gives the density of a point that a ray met on a light. For every
// shape, stretched and tilted, beside a brighter light, DensityOf must give the
// density that SampleLight drew that point with.
//
// The other kinds draw in their own way:
//
// - A point and a parallel distant light are deltas. Each sample holds the
//   illuminance that arrives, over the probability of the choice. A spot
//   lights only within its cone.
// - A dome and a distant light of angle above 0 draw directions, since no point
//   on them has a place. DensityToward must give the density each direction was
//   drawn with.

#include "umbra/render/backend/light/light_sampling.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <numbers>

#include "chi_square.h"
#include "placed_light.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/contract/prim/light.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::light {
namespace {

using integrator::testing::ChartDensity;
using integrator::testing::ChartPoint;
using integrator::testing::PlacedLight;
// A length of a light's shape, as the render data hold it.
using Meters = base::quantity::Meters<double>;
// Where a light is placed.
using ToWorld = base::math::Transformd<base::math::Light, base::math::World>;
// A density of directions in the world.
using Density = density::SolidAngleDensity<base::math::World>;

// A rect 1 m by 1 m.
const contract::prim::Light::Shape kSquare = contract::prim::Light::Rect{
    .width = Meters(1.0),
    .height = Meters(1.0),
    .texture = {},
};

// Lights, and what samples them for a point at the origin.
class Sampled {
 public:
  // `scene` is the sphere around the scene, for the infinite emitters.
  explicit Sampled(std::initializer_list<const contract::prim::Light*> lights,
                   const SceneSphere& scene = {}) {
    spectrum::InitializeSpectralTables(*tables_);
    for (const contract::prim::Light* const light : lights) {
      AddEmitters(*light, arrays_);
    }
    FinishEmitters(arrays_, scene);
  }

  // Returns the light of white at the path's wavelengths, the first of them.
  [[nodiscard]] float White() const {
    return spectrum::WhiteAt(wavelengths_, *tables_).Lanes().front();
  }

  // Returns the table of the emitters.
  [[nodiscard]] EmitterTable Table() const UMBRA_LIFETIMEBOUND {
    return arrays_.View();
  }

  // Returns the sample at `uniforms`, at `time`.
  [[nodiscard]] LightSample At(
      const LightUniforms& uniforms,
      base::quantity::ShutterFraction time = {}) const {
    return SampleLight(arrays_.View(), {.point = {}, .time = time},
                       wavelengths_, uniforms, *tables_);
  }

  // Returns the mean density with which At draws `point` of the emitter
  // `emitter`, at the time 0.
  [[nodiscard]] float DensityAt(
      EmitterIndex emitter,
      const base::math::Pointf<base::math::World>& point) const {
    return DensityOf(arrays_.View(), {.point = {}, .time = {}}, emitter, point)
        .Mean()
        .Value();
  }

 private:
  // The emitters of the lights.
  EmitterArrays arrays_;
  // The tables their colors are uplifted by.
  std::unique_ptr<spectrum::SpectralTables> tables_ =
      std::make_unique<spectrum::SpectralTables>();
  // The wavelengths of the path.
  spectrum::PathWavelengths wavelengths_ =
      spectrum::SampleWavelengths(base::quantity::UniformNumber(0.4F));
};

// Returns the density that `sample` was drawn with.
float DensityOf(const LightSample& sample) {
  return sample.density.Visit(
      [](const density::SpectralDensity<Density>& density) {
        return density.Mean().Value();
      },
      [](density::Delta /*delta*/) { return 0.0F; });
}

// Returns the placement of a rect stretched to 2 m by 0.5 m, tilted by 0.6 rad
// about X and raised 1.5 m. Its −Z side looks down on the origin.
ToWorld Tilted() {
  return ToWorld::Scaling(2.0, 0.5, 1.0) *
         base::math::Transformd<base::math::World, base::math::World>::
             EulerRotation(base::quantity::Radians<double>(0.6),
                           base::quantity::Radians<double>(0.0),
                           base::quantity::Radians<double>(0.0)) *
         base::math::Transformd<base::math::World,
                                base::math::World>::Translation(0.2, 0.3, 1.5);
}

// Where a direction from the origin meets the plane of the tilted rect. The
// test works it out from the geometry.
struct PlaneHit {
  // In the rect's own axes as the world holds them, in meters from its center.
  ChartPoint on_rect;
  // How many square meters of the plane a steradian about the direction holds:
  // d² / |cos θ'|. d is the distance and θ' the angle to the rect's normal.
  double per_steradian = 0.0;
};

// Returns the PlaneHit of the direction of `sample`.
PlaneHit Meet(const LightSample& sample) {
  const std::array direction = {
      static_cast<double>(sample.direction.x()),
      static_cast<double>(sample.direction.y()),
      static_cast<double>(sample.direction.z()),
  };
  // The rect's frame: its center, the tilted Y axis and its normal.
  constexpr std::array kCenter = {0.2, 0.3, 1.5};
  const std::array across = {0.0, std::cos(0.6), std::sin(0.6)};
  const std::array normal = {0.0, std::sin(0.6), -std::cos(0.6)};
  const auto dot = [](const std::array<double, 3>& a,
                      const std::array<double, 3>& b) {
    return (a.at(0) * b.at(0)) + (a.at(1) * b.at(1)) + (a.at(2) * b.at(2));
  };
  const double cosine = dot(direction, normal);
  const double distance = dot(kCenter, normal) / cosine;
  const std::array from_center = {
      (distance * direction.at(0)) - kCenter.at(0),
      (distance * direction.at(1)) - kCenter.at(1),
      (distance * direction.at(2)) - kCenter.at(2),
  };
  return {
      .on_rect = {from_center.at(0), dot(from_center, across)},
      .per_steradian = distance * distance / std::abs(cosine),
  };
}
// SampleLight returns the density that its directions follow. The tilted rect
// has an area of 1 m² in the world, and the directions meet it uniformly. So
// their density per steradian is the area that one steradian covers there.
TEST(SampleLightTest, FollowsItsDensityOverDirections) {
  const PlacedLight rect(kSquare, {Tilted()});
  const Sampled lights({&rect.light});
  const auto sampler =
      [&](const base::math::Point2f<base::math::UnitSquare>& uniform) {
        return Meet(lights.At({.choice = base::quantity::UniformNumber(0.5F),
                               .point = uniform}))
            .on_rect;
      };
  const auto density = [](const ChartPoint& /*point*/) {
    return ChartDensity(1.0F);
  };
  // A little past the edges, where rounding may leave a point.
  constexpr double kEdge = 1.0 + 1e-5;
  EXPECT_TRUE(
      integrator::testing::FollowsDensity(sampler, density,
                                          {
                                              .min = {-kEdge, -0.25 * kEdge},
                                              .max = {kEdge, 0.25 * kEdge},
                                              .columns = 32,
                                              .rows = 32,
                                          },
                                          1000000));
  integrator::testing::SeededUniforms uniforms;
  for (int draw = 0; draw < 1000; ++draw) {
    const LightSample sample =
        lights.At({.choice = base::quantity::UniformNumber(0.5F),
                   .point = uniforms.NextPair()});
    const double expected = Meet(sample).per_steradian;
    EXPECT_NEAR(static_cast<double>(DensityOf(sample)), expected,
                1e-4 * expected);
  }
}

// The density includes the probability of choosing the light. Two lights have
// the same size, and one is three times as bright. So they are chosen with
// probabilities 1/4 and 3/4, which multiply the density of a point.
TEST(SampleLightTest, ReturnsTheProbabilityOfTheChoiceInItsDensity) {
  const PlacedLight rect(kSquare, {Tilted()});
  PlacedLight bright(kSquare, {Tilted()});
  bright.light.intensity = base::quantity::Nits<float>(3.0F);
  const Sampled alone({&rect.light});
  const Sampled both({&rect.light, &bright.light});
  const base::math::Point2f<base::math::UnitSquare> point(0.3F, 0.7F);
  const float density = DensityOf(alone.At(
      {.choice = base::quantity::UniformNumber(0.5F), .point = point}));
  const LightSample first =
      both.At({.choice = base::quantity::UniformNumber(0.2F), .point = point});
  EXPECT_EQ(first.emitter, EmitterIndex(0));
  EXPECT_FLOAT_EQ(DensityOf(first), 0.25F * density);
  const LightSample second =
      both.At({.choice = base::quantity::UniformNumber(0.3F), .point = point});
  EXPECT_EQ(second.emitter, EmitterIndex(1));
  EXPECT_FLOAT_EQ(DensityOf(second), 0.75F * density);
  EXPECT_FLOAT_EQ(second.radiance.Lanes().front(),
                  3.0F * first.radiance.Lanes().front());
}

// A light turned away gives no radiance, and its density is still its own. The
// square faces away from the origin 2 m off, so its density is 4.
TEST(SampleLightTest, GivesNothingFromBehind) {
  const PlacedLight away(kSquare, {ToWorld::Translation(0.0, 0.0, -2.0)});
  const LightSample sample =
      Sampled({&away.light})
          .At({.choice = base::quantity::UniformNumber(0.5F),
               .point = {0.5F, 0.5F}});
  EXPECT_EQ(sample.radiance, spectrum::SampledSpectrum());
  EXPECT_FLOAT_EQ(DensityOf(sample), 4.0F);
}

// A light with no finite density gives nothing, and never a NaN. The first
// light lies in a plane with the point. The second shrinks to nothing at the
// time of the path. The third is drawn at the point itself.
TEST(SampleLightTest, GivesNothingWhereItHasNoDensity) {
  const PlacedLight edge_on(kSquare, {ToWorld::Translation(3.0, 0.0, 0.0)});
  const PlacedLight vanishing(kSquare, {
                                           ToWorld::Translation(0.0, 0.0, 1.0),
                                           ToWorld::Scaling(0.0, 0.0, 0.0),
                                       });
  const PlacedLight around(kSquare, {ToWorld()});
  for (const contract::prim::Light* const light :
       {&edge_on.light, &vanishing.light, &around.light}) {
    const LightSample sample = Sampled({light}).At(
        {.choice = base::quantity::UniformNumber(0.5F), .point = {0.5F, 0.5F}},
        base::quantity::ShutterFraction(1.0F));
    EXPECT_EQ(sample.radiance, spectrum::SampledSpectrum());
    EXPECT_TRUE(std::isinf(DensityOf(sample)));
    EXPECT_TRUE(base::math::IsUnitLength(sample.direction));
    EXPECT_TRUE(base::math::IsUnitLength(sample.normal));
  }
}

// DensityOf gives the density that SampleLight drew a point with. The cases are
// a sphere, a disk, a rect and a cylinder, each stretched, tilted and raised
// above the origin. Each is beside a rect three times as bright.
TEST(DensityOfTest, IsTheDensityOfTheSample) {
  const ToWorld placed =
      ToWorld::Scaling(1.5, 0.7, 1.2) *
      base::math::Transformd<base::math::World, base::math::World>::
          EulerRotation(base::quantity::Radians<double>(0.4),
                        base::quantity::Radians<double>(-0.3),
                        base::quantity::Radians<double>(0.2)) *
      base::math::Transformd<base::math::World, base::math::World>::Translation(
          0.3, -0.2, 2.0);
  PlacedLight bright(kSquare, {ToWorld::Translation(1.0, 0.0, 3.0)});
  bright.light.intensity = base::quantity::Nits<float>(3.0F);
  for (const contract::prim::Light::Shape& shape : {
           contract::prim::Light::Shape(
               contract::prim::Light::Sphere{.radius = Meters(0.5)}),
           contract::prim::Light::Shape(
               contract::prim::Light::Disk{.radius = Meters(0.5)}),
           kSquare,
           contract::prim::Light::Shape(contract::prim::Light::Cylinder{
               .length = Meters(1.0), .radius = Meters(0.2)}),
       }) {
    const PlacedLight light(shape, {placed});
    const Sampled sampled({&light.light, &bright.light});
    integrator::testing::SeededUniforms uniforms;
    for (int draw = 0; draw < 200; ++draw) {
      const LightSample sample =
          sampled.At({.choice = uniforms.Next(), .point = uniforms.NextPair()});
      const float density = DensityOf(sample);
      if (std::isinf(density)) {
        continue;
      }
      // Seen nearly edge on, a point rounds to a density a little apart.
      EXPECT_NEAR(sampled.DensityAt(sample.emitter, sample.point), density,
                  1e-3F * density);
    }
  }
}

// DensityOf is 0 for a light without power. That light is never chosen, so a
// ray that meets it has nothing to weigh against. The other light, of 1 m², is
// always chosen. Its center is √2 m away, at 45°, so its density is
// 2/cos 45° = 2√2.
TEST(DensityOfTest, IsZeroForALightNeverChosen) {
  PlacedLight dark(kSquare, {ToWorld::Translation(0.0, 0.0, 1.0)});
  dark.light.intensity = base::quantity::Nits<float>(0.0F);
  const PlacedLight lit(kSquare, {ToWorld::Translation(1.0, 0.0, 1.0)});
  const Sampled sampled({&dark.light, &lit.light});
  EXPECT_EQ(sampled.DensityAt(EmitterIndex(0), {0.0F, 0.0F, 1.0F}), 0.0F);
  EXPECT_FLOAT_EQ(sampled.DensityAt(EmitterIndex(1), {1.0F, 0.0F, 1.0F}),
                  2.0F * std::numbers::sqrt2_v<float>);
}

// A normalized sphere light of radius 0 and intensity 4 is a point of
// J = 1 cd. Two such points are each chosen half of the time. The one 2 m
// above the origin is a delta, toward +Z. It gives J / d² = 1/4 lux, which
// the sample holds divided by the choice's 1/2.
TEST(SampleLightTest, DrawsAPointAsADelta) {
  PlacedLight above(contract::prim::Light::Sphere{.radius = Meters(0.0)},
                    {ToWorld::Translation(0.0, 0.0, 2.0)});
  above.light.intensity = base::quantity::Nits<float>(4.0F);
  above.light.normalization = contract::prim::Normalization::kNormalized;
  PlacedLight below(contract::prim::Light::Sphere{.radius = Meters(0.0)},
                    {ToWorld::Translation(0.0, 0.0, -2.0)});
  below.light.intensity = base::quantity::Nits<float>(4.0F);
  below.light.normalization = contract::prim::Normalization::kNormalized;
  const Sampled lights({&above.light, &below.light});
  const LightSample sample = lights.At(
      {.choice = base::quantity::UniformNumber(0.2F), .point = {0.3F, 0.6F}});
  EXPECT_EQ(sample.emitter, EmitterIndex(0));
  EXPECT_TRUE(sample.density.Visit(
      [](const density::SpectralDensity<Density>& /*density*/) {
        return false;
      },
      [](density::Delta /*delta*/) { return true; }));
  EXPECT_EQ(sample.point,
            base::math::Pointf<base::math::World>(0.0F, 0.0F, 2.0F));
  EXPECT_EQ(
      sample.direction,
      base::math::Directionf<base::math::World>::FromUnit({0.0F, 0.0F, 1.0F}));
  EXPECT_FLOAT_EQ(base::math::Cosine(sample.normal, sample.direction), -1.0F);
  EXPECT_FLOAT_EQ(sample.radiance.Lanes().front(), 0.5F * lights.White());
}

// A spot is a point with a cone. The cone of 30° about −Z holds the origin
// for a spot above it, and not for one below it.
TEST(SampleLightTest, LightsOnlyWithinASpotsCone) {
  for (const double height : {2.0, -2.0}) {
    PlacedLight spot(contract::prim::Light::Sphere{.radius = Meters(0.0)},
                     {ToWorld::Translation(0.0, 0.0, height)});
    spot.light.normalization = contract::prim::Normalization::kNormalized;
    spot.light.cone_angle =
        base::quantity::Radians<float>(std::numbers::pi_v<float> / 6);
    const LightSample sample =
        Sampled({&spot.light})
            .At({.choice = base::quantity::UniformNumber(0.5F),
                 .point = {0.5F, 0.5F}});
    EXPECT_EQ(sample.radiance == spectrum::SampledSpectrum(), height < 0.0);
  }
}

// A distant light of angle 0 is a delta toward its +Z. Its sample holds its
// illuminance, of 2 lux, and its shadow ray ends beyond the scene: 7 m away
// for a sphere of 2 m whose center is 1 m from the point.
TEST(SampleLightTest, DrawsAParallelDistantLightAsADelta) {
  PlacedLight sun(
      contract::prim::Light::Distant{},
      {ToWorld() *
       base::math::Transformd<base::math::World, base::math::World>::
           EulerRotation(
               base::quantity::Radians<double>(std::numbers::pi / 2.0),
               base::quantity::Radians<double>(0.0),
               base::quantity::Radians<double>(0.0))});
  sun.light.intensity = base::quantity::Nits<float>(2.0F);
  const Sampled lights({&sun.light},
                       {.center = {1.0F, 0.0F, 0.0F},
                        .radius = base::quantity::Meters<float>(2.0F)});
  const LightSample sample = lights.At(
      {.choice = base::quantity::UniformNumber(0.5F), .point = {0.5F, 0.5F}});
  EXPECT_NEAR(sample.direction.y(), -1.0F, 1e-6F);
  EXPECT_NEAR(sample.point.y(), -7.0F, 1e-5F);
  EXPECT_TRUE(std::isinf(1.0F / DensityOf(sample)));
  EXPECT_FLOAT_EQ(sample.radiance.Lanes().front(), 2.0F * lights.White());
}

// A dome and a distant light of 60° draw directions, with the choice in the
// density. DensityToward gives the same density to a ray that leaves the
// scene along each direction. The dome, of the same luminance and a larger
// solid angle, has the more power.
TEST(DensityTowardTest, IsTheDensityOfTheSample) {
  PlacedLight sun(
      contract::prim::Light::Distant{
          .angular_diameter =
              base::quantity::Radians<double>(std::numbers::pi / 3.0)},
      {ToWorld()});
  const PlacedLight sky(contract::prim::Light::Dome{}, {ToWorld()});
  const Sampled lights(
      {&sun.light, &sky.light},
      {.center = {}, .radius = base::quantity::Meters<float>(1.0F)});
  integrator::testing::SeededUniforms uniforms;
  for (int draw = 0; draw < 200; ++draw) {
    const LightSample sample =
        lights.At({.choice = uniforms.Next(), .point = uniforms.NextPair()});
    const float density = DensityOf(sample);
    ASSERT_GT(density, 0.0F);
    EXPECT_NE(sample.radiance, spectrum::SampledSpectrum());
    float total = 0.0F;
    for (const EmitterIndex emitter : lights.Table().infinite) {
      if (emitter == sample.emitter) {
        total = DensityToward(lights.Table(), emitter, {}, sample.direction)
                    .Mean()
                    .Value();
      }
    }
    EXPECT_NEAR(total, density, 1e-5F * density);
  }
}

}  // namespace
}  // namespace umbra::render::backend::light
