// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the table of emitters (see include/umbra/light/emitter.h).
//
// - Each term of a light scales its radiance as defined. A stop of exposure
//   doubles it. The tilt factor and an IES profile's mean multiply it.
// - A light that normalizes its power divides it by its area in the world. A
//   rect and an evenly scaled sphere have simple areas. A sphere stretched
//   along one axis is a spheroid. The spheroid's area has an exact formula to
//   compare with.
// - A rect emits from its −Z side only, mirrored or not, and only within its
//   cone.
// - A moving light follows its motion samples over the shutter.
// - A light is chosen in proportion to its power. A light that emits nothing,
//   or has no area, is never chosen.
// - A point holds its sphere's intensity, and a distant light and a dome their
//   own units. Each kind has its power, an infinite one from the scene's size.

#include "umbra/light/emitter.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <numbers>
#include <vector>

#include "placed_light.h"
#include "umbra/core/quantity.h"
#include "umbra/device/emission.h"
#include "umbra/device/light.h"
#include "umbra/math/box.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"
#include "umbra/spectrum/observer.h"
#include "umbra/spectrum/spectral_tables.h"
#include "umbra/spectrum/wavelengths.h"

namespace umbra::light {
namespace {

using integrator::testing::PlacedLight;
// A length of a light's shape, as the render data hold it.
using Meters = core::Meters<double>;
// Where a light is placed.
using ToWorld = math::Transformd<math::Light, math::World>;
// A direction in the world.
using Direction = math::Directionf<math::World>;

constexpr double kPi = std::numbers::pi;

// A rect 2 m by 3 m, of 6 m².
const device::Light::Shape kRect = device::Light::Rect{
    .width = Meters(2.0),
    .height = Meters(3.0),
    .texture = {},
};
// A sphere of radius 0.5 m, of π m².
const device::Light::Shape kSphere =
    device::Light::Sphere{.radius = Meters(0.5)};

// The tables of `lights`, made as a device's commit makes them.
EmitterArrays ArraysOf(std::initializer_list<const device::Light*> lights) {
  EmitterArrays arrays;
  for (const device::Light* const light : lights) {
    AddEmitters(*light, arrays);
  }
  FinishEmitters(arrays, {});
  return arrays;
}

// Returns the luminance, per unit of white, that the one emitter of `light`
// holds.
float LuminanceOf(const device::Light& light) {
  return ArraysOf({&light}).emitters.at(0).light.rgb.at(0);
}

// Returns what the one emitter of `light`, at `time`, sends along `toward`
// from its center, over the light of white. For a white light, that is its
// luminance there.
float SentAlong(const device::Light& light, const Direction& toward,
                float time = 0.0F) {
  const auto tables = std::make_unique<spectrum::SpectralTables>();
  spectrum::InitializeSpectralTables(*tables);
  const EmitterArrays arrays = ArraysOf({&light});
  const EmitterTable table = arrays.View();
  const spectrum::PathWavelengths wavelengths =
      spectrum::SampleWavelengths(0.4F);
  const Emitter& emitter = EmitterAt(table, 0);
  const Placement to_world = PlacementAt(table, emitter, time);
  const spectrum::SampledSpectrum sent = RadianceOf(
      emitter, to_world,
      {
          .normal = EmittingSide(
              to_world, math::Normalf<math::Light>::Along({0.0F, 0.0F, -1.0F})),
          .toward = toward,
      },
      wavelengths, *tables);
  return sent.Lanes().front() /
         spectrum::WhiteAt(wavelengths, *tables).Lanes().front();
}

// Each term multiplies the light: intensity 3, then 2 stops of exposure, a
// tilt factor of 0.5 and an IES profile's mean of 100. A normalized profile
// multiplies by 1.
TEST(EmitterTest, ScalesItsLightByItsTerms) {
  PlacedLight rect(kRect, {ToWorld()});
  rect.light.intensity = 3.0F;
  EXPECT_FLOAT_EQ(LuminanceOf(rect.light), 3.0F);
  rect.light.exposure = 2.0F;
  EXPECT_FLOAT_EQ(LuminanceOf(rect.light), 12.0F);
  constexpr std::array kTilt = {0.5F};
  rect.light.tilt_factors = kTilt;
  EXPECT_FLOAT_EQ(LuminanceOf(rect.light), 6.0F);
  rect.light.ies_profile = device::IesProfile{};
  rect.light.ies_profile->power = 100.0F;
  EXPECT_FLOAT_EQ(LuminanceOf(rect.light), 600.0F);
  rect.light.ies_profile->normalization = device::Normalization::kNormalized;
  EXPECT_FLOAT_EQ(LuminanceOf(rect.light), 6.0F);
}

// An emitter holds finite light. A light too bright counts as kBrightest. A
// NaN exposure or a negative intensity gives 0.
TEST(EmitterTest, HoldsFiniteLight) {
  PlacedLight rect(kRect, {ToWorld()});
  rect.light.exposure = 1000.0F;
  EXPECT_EQ(LuminanceOf(rect.light), kBrightest);
  rect.light.exposure = std::nanf("");
  EXPECT_EQ(LuminanceOf(rect.light), 0.0F);
  rect.light.exposure = 0.0F;
  rect.light.intensity = -1.0F;
  EXPECT_EQ(LuminanceOf(rect.light), 0.0F);
}

// A light that normalizes its power divides by its area in the world. So the
// luminance of such a light of intensity 1 is one over that area. The cases
// are a rect, scaled or not, and a sphere, scaled evenly or stretched.
TEST(EmitterTest, NormalizesByItsAreaInTheWorld) {
  const auto area_of = [](const device::Light::Shape& shape,
                          const ToWorld& to_world) {
    PlacedLight placed(shape, {to_world});
    placed.light.normalization = device::Normalization::kNormalized;
    return 1.0 / static_cast<double>(LuminanceOf(placed.light));
  };
  EXPECT_NEAR(area_of(kRect, ToWorld()), 6.0, 1e-5);
  EXPECT_NEAR(area_of(kRect, ToWorld::Scaling(2.0, 0.5, 7.0)), 6.0, 1e-5);
  EXPECT_NEAR(area_of(kRect, ToWorld::Scaling(0.001, 0.001, 0.001)), 6e-6,
              1e-11);
  EXPECT_NEAR(area_of(kSphere, ToWorld::Scaling(2.0, 2.0, -2.0)), 4.0 * kPi,
              1e-4);
  // The spheroid of semi-axes a = 0.5, along two axes, and c = 1.5:
  // 2π a² (1 + (c/a) asin(e) / e), e² = 1 − a²/c².
  const double eccentricity = std::sqrt(1.0 - (1.0 / 9.0));
  const double spheroid =
      2.0 * kPi * 0.25 * (1.0 + (3.0 / eccentricity * std::asin(eccentricity)));
  EXPECT_NEAR(area_of(kSphere, ToWorld::Scaling(1.0, 1.0, 3.0)), spheroid,
              0.0025 * spheroid);
  EXPECT_NEAR(area_of(kSphere, ToWorld::Scaling(3.0, 1.0, 1.0)), spheroid,
              0.0025 * spheroid);
}

// A rect emits from one side only, along its −Z. A transform that mirrors Z
// turns that side around. A mirror in the rect's own plane does not.
TEST(EmitterTest, EmitsFromOneSide) {
  const Direction up = Direction::FromUnit({0.0F, 0.0F, 1.0F});
  const PlacedLight rect(kRect, {ToWorld()});
  EXPECT_FLOAT_EQ(SentAlong(rect.light, -up), 1.0F);
  EXPECT_EQ(SentAlong(rect.light, up), 0.0F);
  const PlacedLight mirrored(kRect, {ToWorld::Scaling(1.0, 1.0, -1.0)});
  EXPECT_FLOAT_EQ(SentAlong(mirrored.light, up), 1.0F);
  EXPECT_EQ(SentAlong(mirrored.light, -up), 0.0F);
  // Mirrored in its own plane, it faces the same way.
  const PlacedLight flipped(kRect, {ToWorld::Scaling(-1.0, 1.0, 1.0)});
  EXPECT_FLOAT_EQ(SentAlong(flipped.light, -up), 1.0F);
}

// A light emits within its cone and not outside. That holds also when its
// transform scales it unevenly. The cone's half-angle is 0.5 rad.
TEST(EmitterTest, EmitsWithinItsCone) {
  for (const ToWorld& to_world : {ToWorld(), ToWorld::Scaling(1.0, 1.0, 5.0)}) {
    PlacedLight rect(kRect, {to_world});
    rect.light.cone_angle = core::Radians<float>(0.5F);
    const auto at = [](float angle) {
      return Direction::FromUnit({std::sin(angle), 0.0F, -std::cos(angle)});
    };
    EXPECT_FLOAT_EQ(SentAlong(rect.light, at(0.0F)), 1.0F);
    EXPECT_FLOAT_EQ(SentAlong(rect.light, at(0.49F)), 1.0F);
    EXPECT_EQ(SentAlong(rect.light, at(0.51F)), 0.0F);
  }
}

// A moving light follows its motion samples. They are equally spaced over the
// shutter, and the light moves in a straight line from each to the next.
TEST(EmitterTest, MovesWithinTheShutter) {
  const PlacedLight rect(kRect, {
                                    ToWorld::Translation(0.0, 0.0, 0.0),
                                    ToWorld::Translation(4.0, 0.0, 0.0),
                                    ToWorld::Translation(4.0, 8.0, 0.0),
                                });
  const EmitterArrays arrays = ArraysOf({&rect.light});
  const EmitterTable table = arrays.View();
  const auto x_and_y_at = [&](float time) {
    const math::Pointf<math::World> center = PlacementAt(
        table, EmitterAt(table, 0), time)(math::Pointf<math::Light>());
    return std::array{center.x(), center.y()};
  };
  EXPECT_EQ(x_and_y_at(0.0F), (std::array{0.0F, 0.0F}));
  EXPECT_EQ(x_and_y_at(0.25F), (std::array{2.0F, 0.0F}));
  EXPECT_EQ(x_and_y_at(0.5F), (std::array{4.0F, 0.0F}));
  EXPECT_EQ(x_and_y_at(0.75F), (std::array{4.0F, 4.0F}));
  EXPECT_EQ(x_and_y_at(1.0F), (std::array{4.0F, 8.0F}));
}

// A light is chosen in proportion to its power, Φ = π Y A f. A rect of 6 m²
// and luminance 2, within a cone of 30°, has sin² 30° = 1/4 of 12π. A sphere
// of π m² and luminance 1 has π².
TEST(EmitterTest, IsChosenByItsPower) {
  PlacedLight rect(kRect, {ToWorld()});
  rect.light.intensity = 2.0F;
  rect.light.cone_angle = core::Radians<float>(std::numbers::pi_v<float> / 6);
  const PlacedLight sphere(kSphere, {ToWorld()});
  const EmitterArrays arrays = ArraysOf({&rect.light, &sphere.light});
  EXPECT_NEAR(arrays.powers.at(0), 3.0 * kPi, 1e-5);
  EXPECT_NEAR(arrays.powers.at(1), kPi * kPi, 1e-5);
  ASSERT_EQ(arrays.cumulative.size(), 3U);
  EXPECT_NEAR(static_cast<double>(arrays.cumulative.at(1)), 3.0 / (3.0 + kPi),
              1e-6);
}

// An emitter without power is never chosen, though the table holds it. The
// cases are a black light, a sphere of radius 0, a sphere flattened to a line
// and a rect whose cone is closed.
TEST(EmitterTest, IsNeverChosenWithoutLightOrArea) {
  PlacedLight black(kRect, {ToWorld()});
  black.light.color = {};
  const PlacedLight point(device::Light::Sphere{.radius = Meters(0.0)},
                          {ToWorld()});
  const PlacedLight flat(kSphere, {ToWorld::Scaling(0.0, 0.0, 1.0)});
  PlacedLight shut(kRect, {ToWorld()});
  shut.light.cone_angle = core::Radians<float>(0.0F);
  const EmitterArrays none =
      ArraysOf({&black.light, &point.light, &flat.light, &shut.light});
  EXPECT_EQ(none.emitters.size(), 4U);
  EXPECT_TRUE(none.cumulative.empty());
}

// Every light but a portal adds an emitter per instance. The infinite ones a
// ray may see are listed apart: the dome, and the distant light of angle
// above 0. A distant light of angle 0 is not, since no ray meets its one
// direction.
TEST(EmitterTest, ListsTheInfiniteEmittersThatRaysSee) {
  const PlacedLight parallel(device::Light::Distant{}, {ToWorld()});
  const PlacedLight sun(
      device::Light::Distant{.angular_diameter = core::Radians<double>(0.01)},
      {ToWorld()});
  const PlacedLight sky(device::Light::Dome{}, {ToWorld()});
  const PlacedLight window(device::Light::Portal{}, {ToWorld()});
  const PlacedLight sphere(kSphere, {ToWorld()});
  const EmitterArrays arrays = ArraysOf(
      {&parallel.light, &sun.light, &sky.light, &window.light, &sphere.light});
  ASSERT_EQ(arrays.emitters.size(), 4U);
  EXPECT_EQ(arrays.emitters.at(0).kind, EmitterKind::kDistant);
  EXPECT_EQ(arrays.emitters.at(2).kind, EmitterKind::kDome);
  EXPECT_EQ(arrays.emitters.at(3).kind, EmitterKind::kShape);
  EXPECT_EQ(arrays.infinite, (std::vector<std::uint32_t>{1, 2}));
}

// A sphere treated as a point, or of radius 0, is a point. Its intensity is
// the sphere's, J = L π r², with r its radius in the world: a sphere of
// 0.5 m scaled twice has r = 1 m. Normalized, J = L / 4 whatever r is. A
// sphere of radius 0 that is not normalized emits nothing.
TEST(EmitterTest, GivesAPointTheIntensityOfItsSphere) {
  PlacedLight bulb(device::Light::Sphere{.radius = Meters(0.5),
                                         .kind = device::SphereKind::kPoint},
                   {ToWorld::Scaling(2.0, 2.0, 2.0)});
  bulb.light.intensity = 3.0F;
  EXPECT_EQ(ArraysOf({&bulb.light}).emitters.at(0).kind, EmitterKind::kPoint);
  EXPECT_NEAR(LuminanceOf(bulb.light), 3.0 * kPi, 1e-5);
  bulb.light.normalization = device::Normalization::kNormalized;
  EXPECT_FLOAT_EQ(LuminanceOf(bulb.light), 0.75F);

  PlacedLight tiny(device::Light::Sphere{.radius = Meters(0.0)}, {ToWorld()});
  tiny.light.intensity = 3.0F;
  EXPECT_EQ(ArraysOf({&tiny.light}).emitters.at(0).kind, EmitterKind::kPoint);
  EXPECT_EQ(LuminanceOf(tiny.light), 0.0F);
  tiny.light.normalization = device::Normalization::kNormalized;
  EXPECT_FLOAT_EQ(LuminanceOf(tiny.light), 0.75F);
}

// A distant light of angle 0 holds its illuminance, normalized or not. A
// distant light of half-angle 30° holds its radiance. Normalized, it divides
// by π sin² 30° = π/4, so a surface facing it receives its intensity in lux.
// A dome ignores normalize.
TEST(EmitterTest, NormalizesAnInfiniteLightByItsSolidAngle) {
  PlacedLight parallel(device::Light::Distant{}, {ToWorld()});
  parallel.light.intensity = 2.0F;
  EXPECT_FLOAT_EQ(LuminanceOf(parallel.light), 2.0F);
  parallel.light.normalization = device::Normalization::kNormalized;
  EXPECT_FLOAT_EQ(LuminanceOf(parallel.light), 2.0F);

  PlacedLight wide(device::Light::Distant{.angular_diameter =
                                              core::Radians<double>(kPi / 3.0)},
                   {ToWorld()});
  wide.light.intensity = 2.0F;
  EXPECT_FLOAT_EQ(LuminanceOf(wide.light), 2.0F);
  wide.light.normalization = device::Normalization::kNormalized;
  EXPECT_NEAR(LuminanceOf(wide.light), 8.0 / kPi, 1e-5);

  PlacedLight sky(device::Light::Dome{}, {ToWorld()});
  sky.light.normalization = device::Normalization::kNormalized;
  EXPECT_FLOAT_EQ(LuminanceOf(sky.light), 1.0F);
}

// The power of each kind, for a scene of radius R = 2 m:
//
// - a point of J = 1: 4π, and π within a cone of 60°, which lets through
//   (1 − cos 60°) / 2 = 1/4;
// - a distant light of 2 lux at angle 0: π R² · 2 = 8π;
// - a distant light of 2 nits within 30°: π R² · π · 2 sin² 30° = 2π²;
// - a dome of 1 nit: 4π R² · π = 16π².
TEST(EmitterTest, CountsThePowerOfEachKind) {
  PlacedLight bulb(device::Light::Sphere{.radius = Meters(0.0)}, {ToWorld()});
  bulb.light.intensity = 4.0F;
  bulb.light.normalization = device::Normalization::kNormalized;
  PlacedLight spot(device::Light::Sphere{.radius = Meters(0.0)}, {ToWorld()});
  spot.light.intensity = 4.0F;
  spot.light.normalization = device::Normalization::kNormalized;
  spot.light.cone_angle = core::Radians<float>(std::numbers::pi_v<float> / 3);
  PlacedLight parallel(device::Light::Distant{}, {ToWorld()});
  parallel.light.intensity = 2.0F;
  PlacedLight wide(device::Light::Distant{.angular_diameter =
                                              core::Radians<double>(kPi / 3.0)},
                   {ToWorld()});
  wide.light.intensity = 2.0F;
  const PlacedLight sky(device::Light::Dome{}, {ToWorld()});
  EmitterArrays arrays;
  for (const device::Light* const light :
       std::initializer_list<const device::Light*>{&bulb.light, &spot.light,
                                                   &parallel.light, &wide.light,
                                                   &sky.light}) {
    AddEmitters(*light, arrays);
  }
  FinishEmitters(arrays, {.center = {}, .radius = core::Meters<float>(2.0F)});
  EXPECT_NEAR(arrays.powers.at(0), 4.0 * kPi, 1e-4);
  EXPECT_NEAR(arrays.powers.at(1), kPi, 1e-4);
  EXPECT_NEAR(arrays.powers.at(2), 8.0 * kPi, 1e-4);
  EXPECT_NEAR(arrays.powers.at(3), 2.0 * kPi * kPi, 1e-4);
  EXPECT_NEAR(arrays.powers.at(4), 16.0 * kPi * kPi, 1e-4);
}

// The sphere around a box has the box's center, and half its diagonal for
// radius. The box from (−1, 0, 0) to (3, 2, 4) has a diagonal of 6 m. The
// empty box gives a sphere of radius 0.
TEST(EmitterTest, PutsASphereAroundTheScene) {
  const SceneSphere sphere =
      SphereAround({{-1.0F, 0.0F, 0.0F}, {3.0F, 2.0F, 4.0F}});
  EXPECT_EQ(sphere.center, math::Pointf<math::World>(1.0F, 1.0F, 2.0F));
  EXPECT_FLOAT_EQ(sphere.radius.Value(), 3.0F);
  EXPECT_EQ(SphereAround({}).radius.Value(), 0.0F);
}

}  // namespace
}  // namespace umbra::light
