// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the densities of include/umbra/render/backend/density/density.h, in
// three ways.
//
// What may mix. Two densities add or compare only if they are per unit of the
// same thing, in the same space. These checks run as the test compiles. Each
// one asks whether an expression compiles, so the build fails if a forbidden
// operation is accepted. The tests then check the operations that are allowed,
// on values worked out by hand.
//
// From area to solid angle. The answer is known without any density for a cube
// seen from its center. Its six faces cover all directions, 4π steradians, in
// equal parts, so one face covers 4π/6. The test cuts a face into small
// squares, and draws points on it with the density 1 per square meter. A square
// divided by its density per steradian is the solid angle that it covers. So
// these quotients must add up to 4π/6. A conversion that forgets the squared
// distance, or the cosine, gives another sum.
//
// From space to space. A density can be carried to another space and then
// converted to solid angle, or converted first and then carried. Both orders
// must give the same number.

#include "umbra/render/backend/density/density.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <numbers>
#include <type_traits>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::render::backend::density {
namespace {

using base::math::Light;
using base::math::World;
using WorldPoint = base::math::Pointf<World>;
using WorldNormal = base::math::Normalf<World>;
using LightToWorld = base::math::Transformf<Light, World>;

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Whether `left < right` compiles.
template <typename Left, typename Right>
concept Orderable =
    requires(const Left& left, const Right& right) { left < right; };

// Whether `left == right` compiles.
template <typename Left, typename Right>
concept Comparable =
    requires(const Left& left, const Right& right) { left == right; };

// Whether `left * right` compiles.
template <typename Left, typename Right>
concept Multipliable =
    requires(const Left& left, const Right& right) { left * right; };

// Whether `left / right` compiles.
template <typename Left, typename Right>
concept Divisible =
    requires(const Left& left, const Right& right) { left / right; };

// Whether ToSolidAngle takes a `Converted`, a shaded point of `Shaded` and
// a point and a normal of a light in the world.
template <typename Converted, typename Shaded>
concept ConvertibleToSolidAngle =
    requires(const Converted& density, const base::math::Pointf<Shaded>& shaded,
             const WorldPoint& on_light, const WorldNormal& normal) {
      ToSolidAngle(density, shaded, on_light, normal);
    };

// Whether ToSpace takes a `Carried` at a `Facing` through a transform from
// the light's space to the world.
template <typename Carried, typename Facing>
concept CarriableToWorld = requires(
    const Carried& density, const Facing& facing,
    const LightToWorld& transform) { ToSpace(density, facing, transform); };

// Whether densities of `Left` and of `Right` neither add, compare nor convert.
template <typename Left, typename Right>
inline constexpr bool kApart =
    !Addable<Left, Right> && !Orderable<Left, Right> &&
    !Comparable<Left, Right> && !std::is_convertible_v<Left, Right> &&
    !std::is_constructible_v<Left, Right>;

// Densities of one measure and one space add, as the lobes of a mixture,
// and compare.
static_assert(Addable<SolidAngleDensity<World>, SolidAngleDensity<World>>);
static_assert(Orderable<AreaDensity<World>, AreaDensity<World>>);
static_assert(Comparable<WavelengthDensity, WavelengthDensity>);

// Densities of two measures do not mix, in one space or not, nor do those of
// one measure in two spaces.
static_assert(kApart<SolidAngleDensity<World>, AreaDensity<World>>);
static_assert(kApart<SolidAngleDensity<World>, WavelengthDensity>);
static_assert(kApart<AreaDensity<World>, WavelengthDensity>);
static_assert(kApart<SolidAngleDensity<World>, SolidAngleDensity<Light>>);
static_assert(kApart<AreaDensity<World>, AreaDensity<Light>>);

// A raw number is neither a density nor a probability, and a probability is no
// density. A probability takes part only in a product with a density, which
// keeps the density's type.
static_assert(kApart<AreaDensity<World>, Probability>);
static_assert(!Addable<AreaDensity<World>, float>);
static_assert(!std::is_convertible_v<float, AreaDensity<World>>);
static_assert(!std::is_convertible_v<AreaDensity<World>, float>);
static_assert(!std::is_convertible_v<float, Probability>);
static_assert(!Multipliable<float, AreaDensity<World>>);
static_assert(std::is_same_v<decltype(Probability() * AreaDensity<World>()),
                             AreaDensity<World>>);

// Densities never multiply along a path, and only a contribution, a number,
// is divided by one.
static_assert(
    !Multipliable<SolidAngleDensity<World>, SolidAngleDensity<World>>);
static_assert(Divisible<float, SolidAngleDensity<World>>);
static_assert(!Divisible<SolidAngleDensity<World>, SolidAngleDensity<World>>);

// Only a density per unit area converts to one per unit solid angle, with
// the shaded point in the space of the light's.
static_assert(ConvertibleToSolidAngle<AreaDensity<World>, World>);
static_assert(!ConvertibleToSolidAngle<SolidAngleDensity<World>, World>);
static_assert(!ConvertibleToSolidAngle<AreaDensity<Light>, World>);
static_assert(!ConvertibleToSolidAngle<AreaDensity<World>, Light>);

// A transform carries densities of the space it starts from, an area's at
// a normal and a solid angle's at a direction.
static_assert(CarriableToWorld<AreaDensity<Light>, base::math::Normalf<Light>>);
static_assert(
    CarriableToWorld<SolidAngleDensity<Light>, base::math::Directionf<Light>>);
static_assert(
    !CarriableToWorld<AreaDensity<World>, base::math::Normalf<Light>>);
static_assert(
    !CarriableToWorld<AreaDensity<Light>, base::math::Directionf<Light>>);
static_assert(!CarriableToWorld<WavelengthDensity, base::math::Normalf<Light>>);

// The densities of two choices, each times the probability of its choice, add
// up to the density of the sample: 0.25 × 2 + 0.75 × 4 = 3.5 per steradian.
TEST(DensityTest, AddsTheLobesOfAMixture) {
  const auto mixture = (Probability(0.25F) * SolidAngleDensity<World>(2.0F)) +
                       (Probability(0.75F) * SolidAngleDensity<World>(4.0F));
  EXPECT_EQ(mixture, SolidAngleDensity<World>(3.5F));
  EXPECT_LT(SolidAngleDensity<World>(2.0F), mixture);
}

// A contribution of 3 drawn with the density 0.5 counts 3 / 0.5 = 6.
TEST(DensityTest, DividesAContribution) {
  EXPECT_EQ(3.0F / AreaDensity<World>(0.5F), 6.0F);
  // A light seen edge on is drawn with an infinite density, and gives
  // nothing.
  EXPECT_EQ(
      3.0F / SolidAngleDensity<World>(std::numeric_limits<float>::infinity()),
      0.0F);
}

// The conversion gives the number worked by hand in the header's description. A
// point 2 m away, on a light turned by 60°, has 3 per m² × 2² / (1/2) = 24 per
// steradian.
TEST(ToSolidAngleTest, MatchesAHandComputedCase) {
  const WorldNormal tilted = WorldNormal::Along({std::sqrt(3.0F), 0.0F, -1.0F});
  const SolidAngleDensity<World> density = ToSolidAngle(
      AreaDensity<World>(3.0F), {1.0F, 1.0F, 1.0F}, {1.0F, 1.0F, 3.0F}, tilted);
  EXPECT_NEAR(density.Value(), 24.0F, 1e-4F);
  // Both faces of the light's surface are seen at the same angle.
  EXPECT_EQ(ToSolidAngle(AreaDensity<World>(3.0F), {1.0F, 1.0F, 1.0F},
                         {1.0F, 1.0F, 3.0F}, -tilted),
            density);
}

// A face of a cube covers a sixth of all directions, seen from the center. The
// face is 2 m wide and 1 m away, and is cut into 200 × 200 squares.
TEST(ToSolidAngleTest, SeesASixthOfTheSphereThroughAFaceOfACube) {
  constexpr int kSteps = 200;
  constexpr float kStep = 2.0F / kSteps;
  double steradians = 0.0;
  for (int row = 0; row < kSteps; ++row) {
    for (int column = 0; column < kSteps; ++column) {
      const WorldPoint on_face(
          (kStep * (static_cast<float>(column) + 0.5F)) - 1.0F,
          (kStep * (static_cast<float>(row) + 0.5F)) - 1.0F, 1.0F);
      const SolidAngleDensity<World> density =
          ToSolidAngle(AreaDensity<World>(1.0F), WorldPoint(), on_face,
                       WorldNormal::Along({0.0F, 0.0F, -1.0F}));
      steradians += static_cast<double>(kStep * kStep / density);
    }
  }
  EXPECT_NEAR(steradians, 4.0 * std::numbers::pi / 6.0, 1e-4);
}

// The density is infinite, and not a NaN, where the light shows no area: seen
// edge on, or from a point of the light itself.
TEST(ToSolidAngleTest, IsInfiniteWhereTheLightIsSeenEdgeOn) {
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  const WorldNormal up = WorldNormal::Along({0.0F, 0.0F, 1.0F});
  EXPECT_EQ(ToSolidAngle(AreaDensity<World>(3.0F), {}, {1.0F, 0.0F, 0.0F}, up)
                .Value(),
            kInfinity);
  // From a point of the light itself, no direction leads to it.
  EXPECT_EQ(ToSolidAngle(AreaDensity<World>(3.0F), {}, {}, up).Value(),
            kInfinity);
}

// A transform that scales every axis by s divides a density per area by s², and
// leaves one per solid angle as it is. Scaled by 4, the light spreads the same
// points over 16 times the area: 8 / 16 = 0.5. A direction stays the same, and
// so does its density.
TEST(ToSpaceTest, DividesAnAreaDensityByTheSquareOfAUniformScale) {
  const LightToWorld larger = LightToWorld::Scaling(4.0F, 4.0F, 4.0F);
  EXPECT_FLOAT_EQ(
      ToSpace(AreaDensity<Light>(8.0F),
              base::math::Normalf<Light>::Along({1.0F, 2.0F, 2.0F}), larger)
          .Value(),
      0.5F);
  EXPECT_FLOAT_EQ(
      ToSpace(SolidAngleDensity<Light>(8.0F),
              base::math::Directionf<Light>::FromUnit({0.0F, 0.6F, 0.8F}),
              larger)
          .Value(),
      8.0F);
}

// The transform here scales each axis apart, turns and moves. Through it, the
// density per unit solid angle in the world is the same, whichever of the two
// conversions comes first.
TEST(ToSpaceTest, AgreesWithTheConversionToSolidAngle) {
  const LightToWorld transform =
      LightToWorld::Scaling(0.5F, 2.0F, 3.0F) *
      base::math::Transformf<World, World>::EulerRotation(
          base::quantity::Radians<float>(0.4F),
          base::quantity::Radians<float>(1.1F), {}) *
      base::math::Transformf<World, World>::Translation(5.0F, -2.0F, 1.0F);
  const AreaDensity<Light> on_area(0.7F);
  const base::math::Pointf<Light> shaded(0.3F, -1.0F, 2.0F);
  const base::math::Pointf<Light> on_light(0.1F, 0.4F, -0.5F);
  const auto normal = base::math::Normalf<Light>::Along({0.2F, 0.3F, 1.0F});
  const SolidAngleDensity<World> carried_first =
      ToSolidAngle(ToSpace(on_area, normal, transform), transform(shaded),
                   transform(on_light), transform(normal));
  const SolidAngleDensity<World> converted_first =
      ToSpace(ToSolidAngle(on_area, shaded, on_light, normal),
              base::math::Normalized(on_light - shaded).direction, transform);
  EXPECT_NEAR(converted_first.Value() / carried_first.Value(), 1.0F, 1e-5F);
}

#ifndef NDEBUG

// A debug build aborts on what is no density: a negative density or a NaN, a
// probability outside [0, 1], and a sample drawn where its density is 0.
TEST(DensityDeathTest, AbortsOnWhatIsNoDensity) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(AreaDensity<World>(-1.0F)),
               "fatal: invariant broken: .*never negative");
  EXPECT_DEATH(static_cast<void>(
                   WavelengthDensity(std::numeric_limits<float>::quiet_NaN())),
               "fatal: invariant broken: .*never negative");
  EXPECT_DEATH(static_cast<void>(Probability(1.5F)),
               "fatal: invariant broken: .*within \\[0, 1\\]");
  EXPECT_DEATH(static_cast<void>(1.0F / AreaDensity<World>(0.0F)),
               "fatal: invariant broken: .*where its density");
}

// A debug build aborts on a point that is not finite. Such a point would give
// the density of a light seen edge on, and weigh 0 unseen.
TEST(ToSolidAngleDeathTest, AbortsOnAPointThatIsNotFinite) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  const WorldPoint nowhere(std::numeric_limits<float>::quiet_NaN(), 0.0F, 0.0F);
  EXPECT_DEATH(
      static_cast<void>(ToSolidAngle(AreaDensity<World>(1.0F), nowhere, {},
                                     WorldNormal::Along({0.0F, 0.0F, 1.0F}))),
      "fatal: invariant broken: precondition: .*at a point");
}

#endif

}  // namespace
}  // namespace umbra::render::backend::density
