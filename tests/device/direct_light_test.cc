// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the direct light a first hit is shaded with (see
// include/umbra/device/direct_light.h and
// include/umbra/device/light_tables.h). The estimate is right when, over a
// fine grid of its uniforms, it averages to the radiance a Lambertian
// surface reflects in closed form:
//
// - under a disk of radiance L and radius R, on its axis at a height h
//   and facing it, the irradiance is E = π L R² / (R² + h²);
// - under a sphere of radius R at a distance D, E = π L (R / D)²;
// - under a distant light of a single direction, E = intensity · cos θ;
// - under a uniform dome, E = π L;
//
// and the reflected radiance is ρ E / π. A normalized light gives the same
// light whatever its size; a light emits nothing behind it, outside its
// cone or past a blocker; and a camera ray that meets a light, or nothing,
// sees what it emits towards the camera.

#include "umbra/device/direct_light.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <vector>

#include "umbra/device/light_tables.h"
#include "umbra/device/render_data.h"
#include "umbra/device/sampler.h"

namespace umbra::device {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// The grid of uniforms the estimates average over, per side.
constexpr int kGrid = 128;

// A light of `shape`, of intensity `intensity` and white, placed once by
// the transforms of `placements`.
struct TestLight {
  TestLight(const Light::Shape& shape, float intensity,
            std::span<const Imath::M44d> placement)
      : instances{Instance{.object_to_world = placement, .primvars = {}}} {
    light.shape = shape;
    light.intensity = intensity;
    light.instances = instances;
  }

  // The tables of the light alone, as light id 0.
  [[nodiscard]] LightTables Tables() const {
    LightTables tables;
    ResetTables(tables, 1);
    AddToTables(LightId{0}, HeldEmissionOf(light), tables);
    return tables;
  }

  std::array<Instance, 1> instances;
  Light light;
};

// A white surface at the origin, facing +Z.
constexpr ShadingPoint kFloor{
    .position = Imath::V3f(0.0F),
    .normal = Imath::V3f(0.0F, 0.0F, 1.0F),
    .albedo = Imath::V3f(1.0F),
    .time = 0.0F,
};

const auto kNothingBlocks = [](const ShadowRay&) { return false; };
const auto kEverythingBlocks = [](const ShadowRay&) { return true; };

// The mean of the estimates of `point` lit by the light of `tables`, over a
// kGrid × kGrid grid of uniforms, at the center of each cell, whose shadow
// rays `occluded` tests: the reflected radiance's red channel.
template <typename Occluded>
float MeanEstimate(const LightTables& tables, const ShadingPoint& point,
                   const Occluded& occluded) {
  const SceneLights lights = tables.View();
  const LightEmission& emission = lights.lights.front();
  double sum = 0.0;
  for (int row = 0; row < kGrid; ++row) {
    for (int column = 0; column < kGrid; ++column) {
      const std::array uniforms = {
          (static_cast<float>(column) + 0.5F) / kGrid,
          (static_cast<float>(row) + 0.5F) / kGrid,
      };
      sum += static_cast<double>(
          SampleInstance(lights, emission,
                         {.instance = 0, .uniforms = uniforms}, point, occluded)
              .x);
    }
  }
  return static_cast<float>(sum / (kGrid * kGrid));
}

// A placement scaled along X by `x_scale`, then moved `height` up +Z and
// `offset` along +X.
Imath::M44d Placed(double offset, double height, double x_scale = 1.0) {
  Imath::M44d transform;
  transform.setScale(Imath::V3d(x_scale, 1.0, 1.0));
  transform.x[3][0] = offset;
  transform.x[3][2] = height;
  return transform;
}

TEST(DirectLightTest, ReflectsTheIrradianceOfADiskAboveIt) {
  // A disk of radius 1, 1 m up, emitting down: E = π L / 2.
  const std::array placement = {Placed(0.0, 1.0)};
  const TestLight disk(Light::Disk{.radius = 1.0}, 1.0F, placement);
  EXPECT_NEAR(MeanEstimate(disk.Tables(), kFloor, kNothingBlocks), 0.5F,
              0.005F);
}

TEST(DirectLightTest, ReflectsTheIrradianceOfASphere) {
  // A sphere of radius 0.5, 2 m up: E = π L / 16.
  const std::array placement = {Placed(0.0, 2.0)};
  const TestLight sphere(Light::Sphere{.radius = 0.5}, 1.0F, placement);
  EXPECT_NEAR(MeanEstimate(sphere.Tables(), kFloor, kNothingBlocks),
              1.0F / 16.0F, 0.001F);
}

TEST(DirectLightTest, ReflectsTheIlluminanceOfADistantLightByItsCosine) {
  // Parallel light along +Z, of illuminance 3, onto a surface tilted 60°.
  const std::array placement = {Imath::M44d()};
  const TestLight sun(Light::Distant{.angle = 0.0}, 3.0F, placement);
  ShadingPoint tilted = kFloor;
  tilted.normal = Imath::V3f(std::sin(kPi / 3.0F), 0.0F, std::cos(kPi / 3.0F));
  EXPECT_NEAR(MeanEstimate(sun.Tables(), tilted, kNothingBlocks),
              3.0F * 0.5F / kPi, 1e-5F);
}

TEST(DirectLightTest, ReflectsTheDomesRadianceTimesTheAlbedo) {
  const std::array placement = {Imath::M44d()};
  const TestLight dome(Light::Dome{}, 2.0F, placement);
  ShadingPoint gray = kFloor;
  gray.albedo = Imath::V3f(0.25F);
  EXPECT_NEAR(MeanEstimate(dome.Tables(), gray, kNothingBlocks), 0.5F, 1e-6F);
}

TEST(DirectLightTest, GivesTheSameLightFromANormalizedLightOfAnySize) {
  // Far below a rect, whose size then matters little but through its area:
  // normalized, a rect twice as wide gives the same light.
  const std::array small_placement = {Placed(0.0, 10.0)};
  const std::array wide_placement = {Placed(0.0, 10.0, 2.0)};
  TestLight small(Light::Rect{.width = 1.0, .height = 1.0, .texture = {}}, 1.0F,
                  small_placement);
  TestLight wide(Light::Rect{.width = 1.0, .height = 1.0, .texture = {}}, 1.0F,
                 wide_placement);
  small.light.normalization = Normalization::kNormalized;
  wide.light.normalization = Normalization::kNormalized;
  const float from_small = MeanEstimate(small.Tables(), kFloor, kNothingBlocks);
  const float from_wide = MeanEstimate(wide.Tables(), kFloor, kNothingBlocks);
  // E ≈ L A / h² with L = 1 / A: 1/100, reflected as 1/(100 π), within
  // 1%, which the light's falloff across its width takes off.
  constexpr float kFarField = 0.01F / kPi;
  EXPECT_NEAR(from_small, kFarField, 0.01F * kFarField);
  EXPECT_NEAR(from_wide, kFarField, 0.01F * kFarField);
}

TEST(DirectLightTest, DoublesTheLightWithEachStopOfExposure) {
  const std::array placement = {Placed(0.0, 1.0)};
  TestLight disk(Light::Disk{.radius = 1.0}, 1.0F, placement);
  disk.light.exposure = 1.0F;
  EXPECT_NEAR(MeanEstimate(disk.Tables(), kFloor, kNothingBlocks), 1.0F, 0.01F);
}

TEST(DirectLightTest, GivesNoLightFromBehindARectOrOutsideItsCone) {
  // Below the floor, a rect emits down, away from it.
  const std::array below = {Placed(0.0, -1.0)};
  const TestLight under(Light::Rect{.width = 1.0, .height = 1.0, .texture = {}},
                        1.0F, below);
  EXPECT_EQ(MeanEstimate(under.Tables(), kFloor, kNothingBlocks), 0.0F);
  // A narrow cone straight down misses a point 45° off its axis.
  const std::array side = {Placed(1.0, 1.0)};
  TestLight spot(Light::Disk{.radius = 0.1}, 1.0F, side);
  spot.light.cone_angle = 10.0F;
  EXPECT_EQ(MeanEstimate(spot.Tables(), kFloor, kNothingBlocks), 0.0F);
}

TEST(DirectLightTest, GivesNoLightPastABlocker) {
  const std::array placement = {Placed(0.0, 1.0)};
  const TestLight disk(Light::Disk{.radius = 1.0}, 1.0F, placement);
  EXPECT_EQ(MeanEstimate(disk.Tables(), kFloor, kEverythingBlocks), 0.0F);
}

TEST(DirectLightTest, ShowsWhatALightEmitsTowardsTheCamera) {
  const std::array placement = {Placed(0.0, 1.0)};
  const TestLight rect(Light::Rect{.width = 1.0, .height = 1.0, .texture = {}},
                       4.0F, placement);
  const LightTables tables = rect.Tables();
  const SceneLights lights = tables.View();
  const LightFrame frame = InstanceFrame(lights, 0, 0.0F);
  const Imath::V3f center(0.0F, 0.0F, 1.0F);
  // Seen from below, the side it emits from; and from above.
  EXPECT_EQ(EmittedRadiance(lights.lights.front(), frame, center,
                            Imath::V3f(0.0F, 0.0F, -1.0F)),
            Imath::V3f(4.0F));
  EXPECT_EQ(EmittedRadiance(lights.lights.front(), frame, center,
                            Imath::V3f(0.0F, 0.0F, 1.0F)),
            Imath::V3f(0.0F));
}

TEST(DirectLightTest, ShowsTheDomeAndTheSunWhereRaysMeetNothing) {
  const std::array placement = {Imath::M44d()};
  const TestLight dome(Light::Dome{}, 2.0F, placement);
  const TestLight sun(Light::Distant{.angle = 10.0}, 5.0F, placement);
  LightTables tables;
  ResetTables(tables, 2);
  AddToTables(LightId{0}, HeldEmissionOf(dome.light), tables);
  AddToTables(LightId{1}, HeldEmissionOf(sun.light), tables);
  const SceneLights lights = tables.View();
  // Towards the sun, both; across, the dome alone.
  EXPECT_EQ(BackgroundRadiance(lights, Imath::V3f(0.0F, 0.0F, 1.0F), 0.0F),
            Imath::V3f(7.0F));
  EXPECT_EQ(BackgroundRadiance(lights, Imath::V3f(1.0F, 0.0F, 0.0F), 0.0F),
            Imath::V3f(2.0F));
}

TEST(DirectLightTest, SumsEveryInstanceOfEveryLight) {
  // The dome placed twice lights twice as much.
  const std::array placement = {Imath::M44d()};
  TestLight dome(Light::Dome{}, 1.0F, placement);
  const std::array twice = {
      Instance{.object_to_world = placement, .primvars = {}},
      Instance{.object_to_world = placement, .primvars = {}},
  };
  dome.light.instances = twice;
  const LightTables tables = dome.Tables();
  std::vector<std::byte> cache(kSamplerCacheSize);
  InitializeSamplerCache(cache);
  const Sampler sampler(0, 0, 0, 0, cache.data());
  EXPECT_EQ(DirectLight(tables.View(), kFloor, sampler, kNothingBlocks),
            Imath::V3f(2.0F));
}

}  // namespace
}  // namespace umbra::device
