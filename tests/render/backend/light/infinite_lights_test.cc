// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the infinite emitters: distant lights and domes (see
// include/umbra/render/backend/light/infinite_lights.h).
//
// - A distant light lies toward its own +Z, wherever its transform turns it.
// - A distant light of half-angle 30° draws its directions evenly over its
//   cone, and a dome over the whole sphere. The chi-square test of
//   tests/render/backend/integrator/chi_square.h counts the directions that
//   fall in each cell of a flat grid. The grid lays the directions out by the
//   cosine of their angle to the axis, cos θ, and by the angle φ around it.
//   Cells of equal area then hold equal solid angles.
// - The density that InfiniteDensity gives is the one each direction was
//   drawn with, and 0 outside the cone.
// - A ray sees a distant light's radiance only within its cone, and a dome's
//   everywhere.
// - A shadow ray toward an infinite emitter ends beyond the scene's sphere.

#include "umbra/render/backend/light/infinite_lights.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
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
#include "umbra/base/quantity/uniform_number.h"
#include "umbra/contract/prim/light.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::light {
namespace {

using integrator::testing::ChartDensity;
using integrator::testing::ChartPoint;
using integrator::testing::PlacedLight;
// Where a light is placed.
using ToWorld = base::math::Transformd<base::math::Light, base::math::World>;
// A direction in the world.
using Direction = base::math::Directionf<base::math::World>;

constexpr double kPi = std::numbers::pi;
constexpr double kTurn = 2.0 * kPi;

// The angle by which Turned() turns a light about X, in radians.
constexpr double kTilt = 0.7;

// A placement that turns a light by kTilt about X, and moves it. A distant
// light ignores where it is, and keeps only which way it faces.
ToWorld Turned() {
  return ToWorld() *
         base::math::Transformd<base::math::World, base::math::World>::
             EulerRotation(base::quantity::Radians<double>(kTilt),
                           base::quantity::Radians<double>(0.0),
                           base::quantity::Radians<double>(0.0)) *
         base::math::Transformd<base::math::World,
                                base::math::World>::Translation(5.0, -3.0, 1.0);
}

// The direction toward a distant light that Turned() places: +Z turned by
// kTilt about X.
const std::array<double, 3> kToward = {0.0, -std::sin(kTilt), std::cos(kTilt)};

// The one emitter of a light, as a device holds it.
class OneEmitter {
 public:
  explicit OneEmitter(const contract::prim::Light& light) {
    AddEmitters(light, arrays_);
    FinishEmitters(arrays_, {});
  }

  // The emitter.
  [[nodiscard]] const Emitter& emitter() const UMBRA_LIFETIMEBOUND {
    return arrays_.emitters.front();
  }
  // Where it is.
  [[nodiscard]] Placement to_world() const {
    return PlacementAt(arrays_.View(), emitter(), {});
  }

 private:
  // Its arrays.
  EmitterArrays arrays_;
};

// Returns the point of the chart (cos θ, φ) of `direction` about `axis`. φ is
// measured from `across`, a unit vector at right angles to `axis`.
ChartPoint ChartOf(const Direction& direction,
                   const std::array<double, 3>& axis,
                   const std::array<double, 3>& across) {
  const std::array<double, 3> d = {static_cast<double>(direction.x()),
                                   static_cast<double>(direction.y()),
                                   static_cast<double>(direction.z())};
  const auto dot = [](const std::array<double, 3>& a,
                      const std::array<double, 3>& b) {
    return (a.at(0) * b.at(0)) + (a.at(1) * b.at(1)) + (a.at(2) * b.at(2));
  };
  // axis × across, the third axis of the frame.
  const std::array<double, 3> along = {
      (axis.at(1) * across.at(2)) - (axis.at(2) * across.at(1)),
      (axis.at(2) * across.at(0)) - (axis.at(0) * across.at(2)),
      (axis.at(0) * across.at(1)) - (axis.at(1) * across.at(0)),
  };
  double angle = std::atan2(dot(d, along), dot(d, across));
  if (angle < 0.0) {
    angle += kTurn;
  }
  return {dot(d, axis), angle};
}

// A distant light lies toward its own +Z, turned by its placement.
TEST(InfiniteLightsTest, FindsADistantLightTowardItsZ) {
  const PlacedLight sun(contract::prim::Light::Distant{}, {Turned()});
  const OneEmitter one(sun.light);
  const Direction toward = TowardDistant(one.to_world());
  EXPECT_NEAR(toward.x(), 0.0F, 1e-6F);
  EXPECT_NEAR(toward.y(), static_cast<float>(kToward.at(1)), 1e-6F);
  EXPECT_NEAR(toward.z(), static_cast<float>(kToward.at(2)), 1e-6F);
}

// A distant light of half-angle 30° draws its directions uniformly over its
// cone. The cone covers 2π (1 − cos 30°) steradians. InfiniteDensity gives
// each direction the density it was drawn with.
TEST(InfiniteLightsTest, DrawsUniformlyOverADistantLightsCone) {
  const PlacedLight sun(
      contract::prim::Light::Distant{
          .angular_diameter = base::quantity::Radians<double>(kPi / 3.0)},
      {Turned()});
  const OneEmitter one(sun.light);
  const double lowest = std::cos(kPi / 6.0);
  const double uniform = 1.0 / (kTurn * (1.0 - lowest));
  const std::array<double, 3> across = {1.0, 0.0, 0.0};
  const auto sampler =
      [&](const base::math::Point2f<base::math::UnitSquare>& point) {
        return ChartOf(
            SampleInfinite(one.emitter(), one.to_world(), point).direction,
            kToward, across);
      };
  const auto density = [&](const ChartPoint& /*point*/) {
    return ChartDensity(static_cast<float>(uniform));
  };
  // A little past the cone's rim and its axis, where rounding may leave a
  // direction.
  EXPECT_TRUE(integrator::testing::FollowsDensity(sampler, density,
                                                  {.min = {lowest - 1e-6, 0.0},
                                                   .max = {1.0 + 1e-6, kTurn},
                                                   .columns = 16,
                                                   .rows = 16},
                                                  200000));
  integrator::testing::SeededUniforms uniforms;
  for (int draw = 0; draw < 1000; ++draw) {
    const InfiniteSample sample =
        SampleInfinite(one.emitter(), one.to_world(), uniforms.NextPair());
    EXPECT_TRUE(base::math::IsUnitLength(sample.direction));
    EXPECT_FLOAT_EQ(sample.density.Value(), static_cast<float>(uniform));
    EXPECT_FLOAT_EQ(
        InfiniteDensity(one.emitter(), one.to_world(), sample.direction)
            .Value(),
        static_cast<float>(uniform));
  }
}

// A dome draws its directions uniformly over the whole sphere, of density
// 1/(4π) per steradian.
TEST(InfiniteLightsTest, DrawsUniformlyOverTheSphereForADome) {
  const PlacedLight sky(contract::prim::Light::Dome{}, {Turned()});
  const OneEmitter one(sky.light);
  const auto sampler =
      [&](const base::math::Point2f<base::math::UnitSquare>& point) {
        return ChartOf(
            SampleInfinite(one.emitter(), one.to_world(), point).direction,
            {0.0, 0.0, 1.0}, {1.0, 0.0, 0.0});
      };
  const auto density = [](const ChartPoint& /*point*/) {
    return ChartDensity(static_cast<float>(1.0 / (2.0 * kTurn)));
  };
  EXPECT_TRUE(integrator::testing::FollowsDensity(
      sampler, density,
      // A little past the poles, where rounding may leave a direction.
      {.min = {-1.0 - 1e-6, 0.0},
       .max = {1.0 + 1e-6, kTurn},
       .columns = 16,
       .rows = 16},
      200000));
  const Direction down = Direction::FromUnit({0.0F, 0.0F, -1.0F});
  EXPECT_FLOAT_EQ(InfiniteDensity(one.emitter(), one.to_world(), down).Value(),
                  static_cast<float>(1.0 / (2.0 * kTurn)));
}

// A ray sees a distant light only within its cone, and a dome from every
// direction. The light seen is the emitter's spectrum. Outside the cone, the
// density is 0 too.
TEST(InfiniteLightsTest, IsSeenWithinItsCone) {
  const auto tables = std::make_unique<spectrum::SpectralTables>();
  spectrum::InitializeSpectralTables(*tables);
  const spectrum::PathWavelengths wavelengths =
      spectrum::SampleWavelengths(base::quantity::UniformNumber(0.4F));
  const PlacedLight sun(
      contract::prim::Light::Distant{
          .angular_diameter = base::quantity::Radians<double>(kPi / 3.0)},
      {Turned()});
  const PlacedLight sky(contract::prim::Light::Dome{}, {Turned()});
  const OneEmitter distant(sun.light);
  const OneEmitter dome(sky.light);
  const Direction toward = TowardDistant(distant.to_world());
  const Direction away = -toward;
  const spectrum::SampledSpectrum white =
      SpectrumOf(distant.emitter(), wavelengths, *tables);
  EXPECT_NE(white, spectrum::SampledSpectrum());
  EXPECT_EQ(InfiniteRadiance(distant.emitter(), distant.to_world(), toward,
                             wavelengths, *tables),
            white);
  EXPECT_EQ(InfiniteRadiance(distant.emitter(), distant.to_world(), away,
                             wavelengths, *tables),
            spectrum::SampledSpectrum());
  EXPECT_EQ(InfiniteDensity(distant.emitter(), distant.to_world(), away),
            DirectionDensity());
  EXPECT_EQ(InfiniteRadiance(dome.emitter(), dome.to_world(), away, wavelengths,
                             *tables),
            white);
}

// A shadow ray toward an infinite emitter ends beyond the scene. From a point
// 1 m from the center of a sphere of 2 m, it ends 2 (1 + 2) + 1 = 7 m away.
TEST(InfiniteLightsTest, EndsAShadowRayBeyondTheScene) {
  const SceneSphere scene{.center = {1.0F, 0.0F, 0.0F},
                          .radius = base::quantity::Meters<float>(2.0F)};
  const base::math::Pointf<base::math::World> end =
      BeyondScene(scene, {}, Direction::FromUnit({0.0F, 1.0F, 0.0F}));
  EXPECT_EQ(end, base::math::Pointf<base::math::World>(0.0F, 7.0F, 0.0F));
}

}  // namespace
}  // namespace umbra::render::backend::light
