// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks directions, which are vectors of unit length, that is, of length 1
// (include/umbra/base/math/direction.h).
//
// At compile time:
//
// - A direction is made from a vector only by a normalization or by the
//   checked construction. It never converts from a vector.
// - The cosine takes only values of unit length, directions and normals,
//   of one space.
// - A transformed direction is a vector, since a scale changes its length.
//
// At run time, on values worked by hand:
//
// - The normalization gives the length that the vector had.
// - The cosine, computed as a dot product, is that of the angle between the
//   two directions.
// - A value of unit length is told from the zero and the NaN that a
//   normalization may give.
// - AboutAxis turns +Z to the axis. It keeps the length of what it turns, and
//   its angle to the axis.
// - AboutAxis turns alike about an axis whose z is +0 or −0.
// - The checked construction aborts on a vector not of unit length in a
//   debug build. It checks nothing in Release.

#include "umbra/base/math/direction.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <type_traits>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

// Whether Cosine(left, right) compiles.
template <typename Left, typename Right>
concept HasCosine =
    requires(const Left& left, const Right& right) { Cosine(left, right); };

// Whether Dot(left, right) compiles.
template <typename Left, typename Right>
concept Dottable =
    requires(const Left& left, const Right& right) { Dot(left, right); };

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// The type that `transform(value)` gives.
template <typename Applied, typename Value>
using ImageOf =
    decltype(std::declval<const Applied&>()(std::declval<const Value&>()));

using WorldVector = Vectorf<World>;
using WorldDirection = Directionf<World>;
using WorldNormal = Normalf<World>;
using ObjectDirection = Directionf<Object>;

// A direction comes from a vector only by a normalization or the checked
// construction. It neither converts from a vector nor is built from one.
static_assert(!std::is_convertible_v<WorldVector, WorldDirection>);
static_assert(!std::is_constructible_v<WorldDirection, WorldVector>);
static_assert(!std::is_constructible_v<WorldDirection, float, float, float>);
static_assert(!std::is_default_constructible_v<WorldDirection>);
static_assert(std::is_same_v<decltype(Normalized(WorldVector()).direction),
                             WorldDirection>);
static_assert(std::is_same_v<decltype(WorldDirection::FromUnit(WorldVector())),
                             WorldDirection>);
// Nor is it taken for a vector.
static_assert(!std::is_convertible_v<WorldDirection, WorldVector>);
static_assert(!std::is_constructible_v<WorldVector, WorldDirection>);
static_assert(!Addable<WorldDirection, WorldDirection>);
static_assert(!Dottable<WorldDirection, WorldDirection>);

// The cosine takes values of unit length, of one space and one precision,
// and nothing else.
static_assert(HasCosine<WorldDirection, WorldDirection>);
static_assert(HasCosine<WorldDirection, WorldNormal>);
static_assert(HasCosine<WorldNormal, WorldDirection>);
static_assert(HasCosine<WorldNormal, WorldNormal>);
static_assert(!HasCosine<WorldVector, WorldVector>);
static_assert(!HasCosine<WorldVector, WorldDirection>);
static_assert(!HasCosine<WorldDirection, WorldVector>);
static_assert(!HasCosine<WorldNormal, WorldVector>);
static_assert(!HasCosine<WorldDirection, ObjectDirection>);
static_assert(!HasCosine<WorldDirection, Directiond<World>>);

// A transformed direction is a vector, since the transform may scale it.
static_assert(
    std::is_same_v<ImageOf<Transformf<Object, World>, ObjectDirection>,
                   WorldVector>);

// A change of precision is explicit, and keeps the space.
static_assert(!std::is_convertible_v<Directiond<World>, WorldDirection>);
static_assert(std::is_constructible_v<WorldDirection, Directiond<World>>);
static_assert(!std::is_constructible_v<WorldDirection, Directiond<Object>>);

// The normalization gives the direction and the length the vector had.
// (0, 3, 4) has length 5 and direction (0, 0.6, 0.8).
TEST(DirectionTest, NormalizesAVectorAndGivesItsLength) {
  const Normalization<World, float> normalized =
      Normalized(WorldVector(0.0F, 3.0F, 4.0F));
  EXPECT_FLOAT_EQ(normalized.length, 5.0F);
  EXPECT_EQ(normalized.direction.AsVector(), WorldVector(0.0F, 0.6F, 0.8F));
}

// The zero vector normalizes to zero, of length 0. It has no direction to
// give.
TEST(DirectionTest, NormalizesTheZeroVectorToZero) {
  const Normalization<World, float> normalized = Normalized(WorldVector());
  EXPECT_EQ(normalized.length, 0.0F);
  EXPECT_EQ(normalized.direction.AsVector(), WorldVector());
}

// The cosine of two values of unit length is the cosine of the angle
// between them. The case tilts a direction 60° from +Z, and pairs it with
// +Z as a direction and as a normal.
TEST(DirectionTest, TakesTheCosineOfTheAngleBetweenUnitValues) {
  const WorldDirection up = WorldDirection::FromUnit({0.0F, 0.0F, 1.0F});
  // The direction lies 60° from the vertical, and cos 60° = 1/2.
  const WorldDirection tilted =
      Normalized(WorldVector(0.0F, std::sqrt(3.0F), 1.0F)).direction;
  EXPECT_FLOAT_EQ(Cosine(up, tilted), 0.5F);
  EXPECT_FLOAT_EQ(Cosine(tilted, up), 0.5F);
  const WorldNormal normal = WorldNormal::Along({0.0F, 0.0F, 2.0F});
  EXPECT_FLOAT_EQ(Cosine(normal, tilted), 0.5F);
  EXPECT_FLOAT_EQ(Cosine(-tilted, normal), -0.5F);
  EXPECT_FLOAT_EQ(Cosine(normal, normal), 1.0F);
}

// A transformed direction is a vector of the scaled length. A uniform
// scale by 2 carries +X to the vector (2, 0, 0).
TEST(DirectionTest, TransformsIntoAVectorOfTheScaledLength) {
  const auto object_to_world =
      Transformf<Object, World>::Scaling(2.0F, 2.0F, 2.0F);
  const WorldVector image =
      object_to_world(ObjectDirection::FromUnit({1.0F, 0.0F, 0.0F}));
  EXPECT_EQ(image, WorldVector(2.0F, 0.0F, 0.0F));
  // The image, normalized again, gives the length that scales a ray
  // parameter.
  EXPECT_FLOAT_EQ(Normalized(image).length, 2.0F);
}

// A direction changes precision only by an explicit construction. A double
// (0.6, 0.8, 0) becomes the float (0.6, 0.8, 0).
TEST(DirectionTest, ChangesPrecisionOnlyWhenAsked) {
  const Directiond<World> precise =
      Directiond<World>::FromUnit({0.6, 0.8, 0.0});
  EXPECT_EQ(WorldDirection(precise).AsVector(), WorldVector(0.6F, 0.8F, 0.0F));
}

// IsUnitLength tells a value of unit length from one that is not. A
// normalized value is of unit length, with two exceptions. They are the
// zero vector, and a vector that holds an infinity.
TEST(DirectionTest, TellsAValueOfUnitLength) {
  EXPECT_TRUE(
      IsUnitLength(Normalized(WorldVector(1.0F, -2.0F, 3.0F)).direction));
  EXPECT_TRUE(IsUnitLength(WorldNormal::Along({1.0F, -2.0F, 3.0F})));
  EXPECT_TRUE(IsUnitLength(WorldVector(0.0F, 0.6F, 0.8F)));
  EXPECT_FALSE(IsUnitLength(WorldVector(0.0F, 0.6F, 0.81F)));
  EXPECT_FALSE(IsUnitLength(Normalized(WorldVector()).direction));
  constexpr float kInfinity = std::numeric_limits<float>::infinity();
  EXPECT_FALSE(
      IsUnitLength(Normalized(WorldVector(kInfinity, 0.0F, 0.0F)).direction));
}

// AboutAxis turns +Z to the axis, and keeps a vector's length and its angle
// to the axis. The axes tried are +Z, −Z, +X and a slanted one, so both signs
// of the axis's z are taken. The vector's cosine with +Z is its z. The turned
// vector has that same cosine with each axis.
TEST(DirectionTest, TurnsZToAnAxis) {
  const Vectorf<World> slanted(0.75F, 0.0F, 0.5F);
  const Vectorf<World> local = (1.0F / std::sqrt(0.8125F)) * slanted;
  for (const Vectorf<World>& axis : {
           Vectorf<World>(0.0F, 0.0F, 1.0F),
           Vectorf<World>(0.0F, 0.0F, -1.0F),
           Vectorf<World>(1.0F, 0.0F, 0.0F),
           Normalized(Vectorf<World>(-0.3F, 0.8F, -0.5F)).direction.AsVector(),
       }) {
    const Directionf<World> turned = AboutAxis(axis, local);
    const Directionf<World> up = AboutAxis(axis, {0.0F, 0.0F, 1.0F});
    EXPECT_TRUE(IsUnitLength(turned));
    EXPECT_NEAR(Dot(up.AsVector(), axis), 1.0F, 1e-6F);
    EXPECT_NEAR(Dot(turned.AsVector(), axis), local.z(), 1e-6F);
  }
}

// An axis whose z is zero turns a vector to the same place whichever the sign
// of that zero. The axis is the normal of a cube's −x face, (−1, 0, ±0). By
// hand, with s = 1: f = −1 / (1 + 0) = −1, and across = (1 + 1·1·(−1), 0,
// −1·(−1)) = (0, 0, 1). So the local +X turns to (0, 0, 1), from either zero.
TEST(DirectionTest, TurnsAboutAnAxisAlikeForEitherSignOfAZeroZ) {
  for (const float zero : {0.0F, -0.0F}) {
    const Directionf<World> turned =
        AboutAxis(Vectorf<World>(-1.0F, 0.0F, zero), {1.0F, 0.0F, 0.0F});
    EXPECT_EQ(turned.AsVector(), Vectorf<World>(0.0F, 0.0F, 1.0F))
        << "z = " << (std::signbit(zero) ? "-0" : "+0");
  }
}

#ifdef NDEBUG

// The checked construction checks nothing in Release. A vector of length 2
// comes through as it is.
TEST(DirectionTest, ChecksNothingInRelease) {
  const WorldDirection unchecked = WorldDirection::FromUnit({0.0F, 0.0F, 2.0F});
  EXPECT_EQ(unchecked.AsVector(), WorldVector(0.0F, 0.0F, 2.0F));
}

#else

// The checked construction aborts in a debug build on a vector not of unit
// length. The case is a vector of length 2.
TEST(DirectionDeathTest, AbortsOnAVectorNotOfUnitLength) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(WorldDirection::FromUnit({0.0F, 0.0F, 2.0F})),
               "fatal: invariant broken: .*unit length");
}

#endif

}  // namespace
}  // namespace umbra::base::math
