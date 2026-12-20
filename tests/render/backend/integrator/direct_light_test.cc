// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of direct light (see
// include/umbra/render/backend/integrator/direct_light.h). The mean of many
// estimates must be the light that geometry predicts. Nothing stands between
// the surface and the lights here.
//
// A matte surface of albedo 1 under a light of luminance L sends back L · F.
// F is a form factor (tests/render/backend/integrator/form_factors.h, which
// also owns the tolerance). Each shape has a formula for F, from a point right
// below the light:
//
// - A sphere of radius R, its center at distance d: F = R²/d².
// - A disk of radius R, at distance d: F = R²/(R² + d²).
// - A rect, from below its corner: FactorOfRectCorner.
// - A cylinder whose axis is at distance d: the formula is in its test.
//
// Each light has a transform that scales it. A density that ignored the
// transform would fail.
//
// The white furnace. Inside a closed box whose six walls all emit L, every
// direction is equally bright. So a matte surface of albedo 1 sends back L,
// whichever way it faces. Lights chosen with a wrong probability would show.
//
// Each estimate is divided by the white at its own wavelength, so the
// wavelengths add no noise. The estimates count the lights alone. The BSDF's
// density is left out of their weight, so the weight is 1.
// tests/render/backend/integrator/indirect_light_test.cc weighs the two
// strategies together.
//
// Sources:
// - Robert Siegel and John R. Howell, "Thermal Radiation Heat Transfer".
// - John R. Howell, "A Catalog of Radiation Heat Transfer Configuration
//   Factors", https://www.thermalradiation.net. It gives the form factors of
//   a plane element to a sphere, a disk, a rect from its corner, and a
//   cylinder from its end. A sum over the cylinder's side confirms the last.

#include "umbra/render/backend/integrator/direct_light.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <numbers>

#include "form_factors.h"
#include "placed_light.h"
#include "seeded_uniforms.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/light.h"
#include "umbra/render/backend/density/density.h"
#include "umbra/render/backend/density/sampled_density.h"
#include "umbra/render/backend/density/spectral_density.h"
#include "umbra/render/backend/light/emitter.h"
#include "umbra/render/backend/light/light_sampling.h"
#include "umbra/render/backend/material/lambert.h"
#include "umbra/render/backend/spectrum/observer.h"
#include "umbra/render/backend/spectrum/sampled_spectrum.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "umbra/render/backend/spectrum/wavelengths.h"

namespace umbra::render::backend::integrator {
namespace {

using testing::PlacedLight;
// A length of a light's shape, as the render data hold it.
using Meters = base::quantity::Meters<double>;
// Where a light is placed.
using ToWorld = base::math::Transformd<base::math::Light, base::math::World>;
// A motion of the world itself, after a light is placed.
using InWorld = base::math::Transformd<base::math::World, base::math::World>;
// A direction in the world.
using Direction = base::math::Directionf<base::math::World>;

constexpr double kPi = std::numbers::pi;
// The samples of each estimate.
constexpr std::uint32_t kSamples = 1U << 18U;

// The turn by `x_angle` then `y_angle` radians, about X and Y.
InWorld Turn(double x_angle, double y_angle) {
  return InWorld::EulerRotation(base::quantity::Radians<double>(x_angle),
                                base::quantity::Radians<double>(y_angle),
                                base::quantity::Radians<double>(0.0));
}

// Lambert's BSDF with a density of 0, so that a light drawn alone weighs 1.
class LightAlone {
 public:
  explicit LightAlone(const material::Lambert<base::math::World>& bsdf)
      : bsdf_(bsdf) {}

  spectrum::SampledSpectrum operator()(const Direction& incoming,
                                       const Direction& outgoing) const {
    return bsdf_(incoming, outgoing);
  }

  [[nodiscard]] const base::math::Normalf<base::math::World>& normal() const {
    return bsdf_.normal();
  }

  [[nodiscard]] static density::SpectralDensity<
      density::SolidAngleDensity<base::math::World>>
  Density(const Direction& /*incoming*/, const Direction& /*outgoing*/) {
    return density::SpectralDensity(
        density::SolidAngleDensity<base::math::World>());
  }

 private:
  material::Lambert<base::math::World> bsdf_;
};

// An estimate of Σ L F, the mean of kSamples samples. A surface of albedo 1
// lies at the origin, with normal `normal`. It sends the light of `lights`
// back along that normal. The result is divided by the light of white at the
// same wavelength.
double MeanLight(std::initializer_list<const contract::prim::Light*> lights,
                 const base::math::Vectorf<base::math::World>& normal) {
  const auto tables = std::make_unique<spectrum::SpectralTables>();
  spectrum::InitializeSpectralTables(*tables);
  light::EmitterArrays arrays;
  for (const contract::prim::Light* const light : lights) {
    light::AddEmitters(*light, arrays);
  }
  light::FinishEmitters(arrays, {});
  const spectrum::PathWavelengths wavelengths =
      spectrum::SampleWavelengths(0.4F);
  const LightAlone bsdf(material::Lambert<base::math::World>(
      spectrum::SampledSpectrum(1.0F),
      base::math::Normalf<base::math::World>::Along(normal)));
  const Direction outgoing = base::math::Normalized(normal).direction;
  testing::SeededUniforms uniforms;
  double sum = 0.0;
  for (std::uint32_t sample = 0; sample < kSamples; ++sample) {
    const light::LightSample drawn = light::SampleLight(
        arrays.View(), {.point = {}, .time = {}}, wavelengths,
        {.choice = uniforms.Next(), .point = uniforms.NextPair()}, *tables);
    sum += static_cast<double>(
        UnoccludedLight(PathWeight{}, bsdf, outgoing, drawn).Lanes().front());
  }
  const float white = spectrum::WhiteAt(wavelengths, *tables).Lanes().front();
  return sum / static_cast<double>(white) / kSamples;
}

// How far from `factor` the mean of kSamples samples may lie, each sample
// at most `largest` (see tests/render/backend/integrator/form_factors.h).
double ToleranceOf(double factor, double largest) {
  return testing::FactorTolerance(
      factor,
      {.largest = largest, .spectral_deviation = 0.0, .count = kSamples});
}

constexpr base::math::Vectorf<base::math::World> kUp(0.0F, 0.0F, 1.0F);

// Direct light matches the form factor of a sphere, R²/d². The case is a
// sphere of radius 0.5, scaled by 2: R = 1 at d = 3, so F = 1/9. Its
// surface of 4π is at least 2 away, so B = 4π / (π 2²) = 1.
TEST(DirectLightTest, MatchesTheFormFactorOfASphere) {
  const PlacedLight sphere(
      contract::prim::Light::Sphere{.radius = Meters(0.5)},
      {ToWorld::Scaling(2.0, 2.0, 2.0) * InWorld::Translation(0.0, 0.0, 3.0)});
  constexpr double kFactor = 1.0 / 9.0;
  EXPECT_NEAR(MeanLight({&sphere.light}, kUp), kFactor,
              ToleranceOf(kFactor, 1.0));
}

// Direct light falls with the cosine to a sphere. A sphere wholly above the
// horizon gives its form factor times the cosine toward its center. The
// case tilts the normal by 0.8 radians.
TEST(DirectLightTest, FallsWithTheCosineToASphere) {
  const PlacedLight sphere(contract::prim::Light::Sphere{.radius = Meters(1.0)},
                           {ToWorld::Translation(0.0, 0.0, 3.0)});
  const base::math::Vectorf<base::math::World> tilted(0.0F, std::sin(0.8F),
                                                      std::cos(0.8F));
  const double factor = std::cos(0.8) / 9.0;
  EXPECT_NEAR(MeanLight({&sphere.light}, tilted), factor,
              ToleranceOf(factor, 1.0));
}

// Direct light matches the form factor of a disk, R²/(R² + d²). The case is
// a disk of radius 1.5, scaled by 2/3: R = 1 at d = 2, so F = 0.2. The
// bound is B = π / (π 2²) = 1/4.
TEST(DirectLightTest, MatchesTheFormFactorOfADisk) {
  const PlacedLight disk(contract::prim::Light::Disk{.radius = Meters(1.5)},
                         {
                             ToWorld::Scaling(2.0 / 3.0, 2.0 / 3.0, 5.0) *
                                 InWorld::Translation(0.0, 0.0, 2.0),
                         });
  constexpr double kFactor = 0.2;
  EXPECT_NEAR(MeanLight({&disk.light}, kUp), kFactor,
              ToleranceOf(kFactor, 0.25));
}

// Direct light matches the form factor of a rect, seen from below its
// corner. The case is a rect of 2 m by 0.5 m, stretched to 2 m by 3 m, at
// d = 1. One corner lies right above the point: X = 2, Y = 3. The bound is
// B = 6 / (π 1²).
TEST(DirectLightTest, MatchesTheFormFactorOfARect) {
  const PlacedLight rect(
      contract::prim::Light::Rect{
          .width = Meters(2.0),
          .height = Meters(0.5),
          .texture = {},
      },
      {ToWorld::Scaling(1.0, 6.0, 1.0) * InWorld::Translation(1.0, 1.5, 1.0)});
  const double factor = testing::FactorOfRectCorner(2.0, 3.0);
  EXPECT_NEAR(MeanLight({&rect.light}, kUp), factor,
              ToleranceOf(factor, 6.0 / kPi));
}

// Direct light matches the form factor of a cylinder. The case is a
// cylinder of radius 0.25 and length 2, along X at d = 1. Its middle lies
// right above the point. Its factor is twice that of one half, whose end
// lies above the point. The side's area is 2π · 0.25 · 2 = π. The side is at
// least 0.75 away, so B = 1/0.75².
TEST(DirectLightTest, MatchesTheFormFactorOfACylinder) {
  const PlacedLight cylinder(
      contract::prim::Light::Cylinder{.length = Meters(1.0),
                                      .radius = Meters(0.125)},
      {ToWorld::Scaling(2.0, 2.0, 2.0) * InWorld::Translation(0.0, 0.0, 1.0)});
  // L = ℓ/R and H = d/R of one half.
  constexpr double kLength = 4.0;
  constexpr double kHeight = 4.0;
  constexpr double kX =
      ((1.0 + kHeight) * (1.0 + kHeight)) + (kLength * kLength);
  constexpr double kY =
      ((1.0 - kHeight) * (1.0 - kHeight)) + (kLength * kLength);
  const double half =
      (std::atan(kLength / std::sqrt((kHeight * kHeight) - 1.0)) /
       (kPi * kHeight)) +
      (kLength / kPi *
       (((kX - (2.0 * kHeight)) / (kHeight * std::sqrt(kX * kY)) *
         std::atan(std::sqrt(kX * (kHeight - 1.0) / (kY * (kHeight + 1.0))))) -
        (std::atan(std::sqrt((kHeight - 1.0) / (kHeight + 1.0))) / kHeight)));
  EXPECT_NEAR(MeanLight({&cylinder.light}, kUp), 2.0 * half,
              ToleranceOf(2.0 * half, 1.0 / (0.75 * 0.75)));
}

// A closed box of lights returns their light, whichever way the surface
// faces: the white furnace. Six rects close a box around the origin, each
// facing in. Their areas differ, and so do their probabilities,
// Pᵢ = Aᵢ / ΣA. So B is the largest cos θ cos θ' Aᵢ / (π d² Pᵢ), at most
// ΣA / (π d²). Here d is at least 1, and ΣA = 2 (2 · 3 + 2 · 4 + 3 · 4) = 52.
TEST(DirectLightTest, ReturnsTheLightOfAClosedBox) {
  const auto wall = [](double width, double height, const InWorld& turn) {
    return std::make_unique<PlacedLight>(
        contract::prim::Light::Rect{
            .width = Meters(width),
            .height = Meters(height),
            .texture = {},
        },
        std::initializer_list<ToWorld>{ToWorld() * turn});
  };
  // 2 m along X, 3 m along Y and 4 m along Z. A rect faces −Z until it turns.
  const auto above = wall(2.0, 3.0, InWorld::Translation(0.0, 0.0, 2.0));
  const auto below =
      wall(2.0, 3.0, InWorld::Translation(0.0, 0.0, 2.0) * Turn(kPi, 0.0));
  const auto front = wall(
      2.0, 4.0, InWorld::Translation(0.0, 0.0, 1.5) * Turn(kPi / 2.0, 0.0));
  const auto back = wall(
      2.0, 4.0, InWorld::Translation(0.0, 0.0, 1.5) * Turn(-kPi / 2.0, 0.0));
  const auto right = wall(
      4.0, 3.0, InWorld::Translation(0.0, 0.0, 1.0) * Turn(0.0, kPi / 2.0));
  const auto left = wall(
      4.0, 3.0, InWorld::Translation(0.0, 0.0, 1.0) * Turn(0.0, -kPi / 2.0));
  for (const base::math::Vectorf<base::math::World>& normal : {
           kUp,
           base::math::Vectorf<base::math::World>(1.0F, -2.0F, 0.5F),
           base::math::Vectorf<base::math::World>(-3.0F, 0.1F, -1.0F),
       }) {
    EXPECT_NEAR(MeanLight(
                    {
                        &above->light,
                        &below->light,
                        &front->light,
                        &back->light,
                        &right->light,
                        &left->light,
                    },
                    normal),
                1.0, ToleranceOf(1.0, 52.0 / kPi));
  }
}

// Direct light is always finite. Two samples would break the film. The
// first is so near the surface that its quotient overflows. The second is a
// light seen edge-on, of infinite density. Both give no light. The light is
// drawn alone. Weighed against the BSDF, the first would not overflow.
TEST(DirectLightTest, IsAlwaysFinite) {
  const Direction up = Direction::FromUnit(kUp);
  const LightAlone bsdf(material::Lambert<base::math::World>(
      spectrum::SampledSpectrum(1.0F),
      base::math::Normalf<base::math::World>::Along(kUp)));
  for (const float density : {
           std::numeric_limits<float>::min(),
           std::numeric_limits<float>::infinity(),
       }) {
    const light::LightSample sample{
        .emitter = light::EmitterIndex(0),
        .point = {0.0F, 0.0F, 1.0F},
        .normal = base::math::Normalf<base::math::World>::Along(-kUp),
        .direction = up,
        .radiance = spectrum::SampledSpectrum(light::kBrightest),
        .density = density::SpectralDensity(
            density::SolidAngleDensity<base::math::World>(density)),
    };
    EXPECT_EQ(UnoccludedLight(PathWeight{}, bsdf, up, sample),
              spectrum::SampledSpectrum());
  }
}

// Both ends of a shadow ray leave their surfaces, toward each other. The
// offset grows with the distance from the origin, and stays too small to
// see. At 100 m from the origin it is below half a millimeter.
TEST(ShadowRayTest, LeavesBothSurfaces) {
  for (const float distance : {0.01F, 1.0F, 100.0F}) {
    const base::math::Pointf<base::math::World> shaded(distance, distance,
                                                       0.0F);
    const base::math::Pointf<base::math::World> on_light(distance, distance,
                                                         distance);
    const ShadowRay ray = ShadowRayBetween(
        {
            .point = shaded,
            .normal = base::math::Normalf<base::math::World>::Along(kUp),
            .reach = base::math::Reach(on_light),
        },
        {
            .point = on_light,
            .normal = base::math::Normalf<base::math::World>::Along(-kUp),
            .reach = base::math::Reach(on_light),
        });
    const float end = ray.origin.z() + ray.direction.z();
    EXPECT_GT(ray.origin.z(), 0.0F);
    EXPECT_LT(ray.origin.z(), 1e-6F * 2.0F * distance);
    EXPECT_LT(end, distance);
    EXPECT_GT(end, distance * (1.0F - 5e-6F));
    EXPECT_EQ(ray.origin.x(), distance);
  }
}

}  // namespace
}  // namespace umbra::render::backend::integrator
