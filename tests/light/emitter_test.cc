// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the table of emitters (see include/umbra/light/emitter.h).
//
// - Each term of a light scales its radiance as defined: a stop of exposure
//   doubles it, and the tilt factor and an IES profile's mean multiply it.
// - A light that normalizes its power divides it by its area in the world. A
//   rect and an evenly scaled sphere have simple areas. A sphere stretched
//   along one axis is a spheroid, whose area has an exact formula to compare
//   with.
// - A rect emits from its −Z side only, mirrored or not, and only within its
//   cone.
// - A moving light follows its motion samples over the shutter.
// - A light is chosen in proportion to its power. A light that emits nothing,
//   or has no area, is never chosen.

#include "umbra/light/emitter.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <initializer_list>
#include <memory>
#include <numbers>

#include "placed_light.h"
#include "umbra/core/quantity.h"
#include "umbra/device/emission.h"
#include "umbra/device/light.h"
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
  FinishEmitters(arrays);
  return arrays;
}

// The luminance, per unit of white, the one emitter of `light` holds.
float LuminanceOf(const device::Light& light) {
  return ArraysOf({&light}).emitters.at(0).light.rgb.at(0);
}

// What the one emitter of `light`, at `time`, sends along `toward` from its
// center, over the light of white: its luminance there, for a white light.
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

// A light a scene makes absurdly bright, or of a NaN, still holds finite
// numbers.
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

// The luminance of a light of intensity 1 that normalizes its power is one over
// its area.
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

// A rect emits along its −Z, which a transform that mirrors Z turns around.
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

// Within its cone, and not outside, also when its transform scales it unevenly.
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

// Its motion samples are equally spaced over the shutter, and it moves in a
// straight line from each to the next.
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

// Φ = π Y A f: a rect of 6 m² and luminance 2, within a cone of 30°, has sin²
// 30° = 1/4 of 12π; a sphere of π m² and luminance 1 has π².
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

// A light without a shape rays meet adds no emitter.
TEST(EmitterTest, HoldsOnlyLightsWithAShape) {
  const PlacedLight sun(device::Light::Distant{}, {ToWorld()});
  const PlacedLight sky(device::Light::Dome{}, {ToWorld()});
  const PlacedLight sphere(kSphere, {ToWorld()});
  EXPECT_EQ(ArraysOf({&sun.light, &sky.light, &sphere.light}).emitters.size(),
            1U);
}

}  // namespace
}  // namespace umbra::light
