// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the directions of include/umbra/math/direction.h. At compile time:
// a direction is made from a vector only by a normalization or by the
// checked construction, never converted from one; the cosine takes only
// values of unit length, directions and normals, of one space; a
// transformed direction is a vector, since a scale changes its length. At
// run time, on values worked by hand: the normalization gives the length
// the vector had, the cosine is the cosine of the angle, a value of unit
// length is told from the zero and the NaN a normalization may give, the
// checked construction aborts on a vector that is not of unit length in a debug
// build, and checks nothing in Release.

#include "umbra/math/direction.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <type_traits>

#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::math {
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

// The type `transform(value)` gives.
template <typename Applied, typename Value>
using ImageOf =
    decltype(std::declval<const Applied&>()(std::declval<const Value&>()));

using WorldVector = Vectorf<World>;
using WorldDirection = Directionf<World>;
using WorldNormal = Normalf<World>;
using ObjectDirection = Directionf<Object>;

// A direction comes from a vector only by a normalization or the checked
// construction: it neither converts from one nor is built from one.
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

// The cosine takes values of unit length, of one space, and nothing else.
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

// A transformed direction is a vector: the transform may scale it.
static_assert(
    std::is_same_v<ImageOf<Transformf<Object, World>, ObjectDirection>,
                   WorldVector>);

// A change of precision is asked for, and keeps the space.
static_assert(!std::is_convertible_v<Directiond<World>, WorldDirection>);
static_assert(std::is_constructible_v<WorldDirection, Directiond<World>>);
static_assert(!std::is_constructible_v<WorldDirection, Directiond<Object>>);

TEST(DirectionTest, NormalizesAVectorAndGivesItsLength) {
  const Normalization<World, float> normalized =
      Normalized(WorldVector(0.0F, 3.0F, 4.0F));
  EXPECT_FLOAT_EQ(normalized.length, 5.0F);
  EXPECT_EQ(normalized.direction.AsVector(), WorldVector(0.0F, 0.6F, 0.8F));
}

TEST(DirectionTest, NormalizesTheZeroVectorToZero) {
  const Normalization<World, float> normalized = Normalized(WorldVector());
  EXPECT_EQ(normalized.length, 0.0F);
  EXPECT_EQ(normalized.direction.AsVector(), WorldVector());
}

TEST(DirectionTest, TakesTheCosineOfTheAngleBetweenUnitValues) {
  const WorldDirection up = WorldDirection::FromUnit({0.0F, 0.0F, 1.0F});
  // 60° from the vertical: cos 60° = 1/2.
  const WorldDirection tilted =
      Normalized(WorldVector(0.0F, std::sqrt(3.0F), 1.0F)).direction;
  EXPECT_FLOAT_EQ(Cosine(up, tilted), 0.5F);
  EXPECT_FLOAT_EQ(Cosine(tilted, up), 0.5F);
  const WorldNormal normal = WorldNormal::Along({0.0F, 0.0F, 2.0F});
  EXPECT_FLOAT_EQ(Cosine(normal, tilted), 0.5F);
  EXPECT_FLOAT_EQ(Cosine(-tilted, normal), -0.5F);
  EXPECT_FLOAT_EQ(Cosine(normal, normal), 1.0F);
}

TEST(DirectionTest, TransformsIntoAVectorOfTheScaledLength) {
  const auto object_to_world =
      Transformf<Object, World>::Scaling(2.0F, 2.0F, 2.0F);
  const WorldVector image =
      object_to_world(ObjectDirection::FromUnit({1.0F, 0.0F, 0.0F}));
  EXPECT_EQ(image, WorldVector(2.0F, 0.0F, 0.0F));
  // Normalized again, it holds the length a ray's parameter is scaled by.
  EXPECT_FLOAT_EQ(Normalized(image).length, 2.0F);
}

TEST(DirectionTest, ChangesPrecisionOnlyWhenAsked) {
  const Directiond<World> precise =
      Directiond<World>::FromUnit({0.6, 0.8, 0.0});
  EXPECT_EQ(WorldDirection(precise).AsVector(), WorldVector(0.6F, 0.8F, 0.0F));
}

// Normalized values are of unit length but for what they were made from: the
// zero vector, and one whose length overflows.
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

#ifdef NDEBUG

TEST(DirectionTest, ChecksNothingInRelease) {
  const WorldDirection unchecked = WorldDirection::FromUnit({0.0F, 0.0F, 2.0F});
  EXPECT_EQ(unchecked.AsVector(), WorldVector(0.0F, 0.0F, 2.0F));
}

#else

TEST(DirectionDeathTest, AbortsOnAVectorNotOfUnitLength) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(WorldDirection::FromUnit({0.0F, 0.0F, 2.0F})),
               "fatal: invariant broken: .*unit length");
}

#endif

}  // namespace
}  // namespace umbra::math
