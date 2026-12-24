// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that points, vectors, normals (include/umbra/base/math/values.h) and
// transforms (include/umbra/base/math/transform.h) take part only in operations
// that have a meaning. These do not compile:
//
// - two points added;
// - any operation across two spaces;
// - a transform applied to a value outside the space it starts from;
// - a normal used as a vector;
// - a change of precision that is not asked for.
//
// Each check asks whether an expression compiles. A forbidden operation
// that compiles fails the build.
//
// At run time, the test checks the operations that do compile, on values
// worked by hand. It also checks that a debug build aborts on a normal
// made from the zero vector, which has no direction.

#include "umbra/base/math/spaces.h"

#include <gtest/gtest.h>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

// Whether `left - right` compiles.
template <typename Left, typename Right>
concept Subtractable =
    requires(const Left& left, const Right& right) { left - right; };

// Whether Dot(left, right) compiles.
template <typename Left, typename Right>
concept Dottable =
    requires(const Left& left, const Right& right) { Dot(left, right); };

// Whether `transform(value)` compiles.
template <typename Applied, typename Value>
concept Appliable = requires(const Applied& transform, const Value& value) {
  transform(value);
};

// Whether `first * second` compiles.
template <typename First, typename Second>
concept Composable =
    requires(const First& first, const Second& second) { first * second; };

using WorldPoint = Pointf<World>;
using WorldVector = Vectorf<World>;
using WorldNormal = Normalf<World>;
using ObjectPoint = Pointf<Object>;
using ObjectVector = Vectorf<Object>;
using ObjectNormal = Normalf<Object>;
using ObjectToWorld = Transformf<Object, World>;
using WorldToCamera = Transformf<World, Camera>;
using DomeVector = Vectorf<Dome>;
using LightVector = Vectorf<Light>;
using DomeToLight = Transformf<Dome, Light>;

// The operations that have a meaning compile.
static_assert(Subtractable<WorldPoint, WorldPoint>);
static_assert(Addable<WorldPoint, WorldVector>);
static_assert(Subtractable<WorldPoint, WorldVector>);
static_assert(Addable<WorldVector, WorldVector>);
static_assert(Subtractable<WorldVector, WorldVector>);
static_assert(Dottable<WorldVector, WorldVector>);
static_assert(Dottable<WorldNormal, WorldVector>);
static_assert(Appliable<ObjectToWorld, ObjectPoint>);
static_assert(Appliable<ObjectToWorld, ObjectVector>);
static_assert(Appliable<ObjectToWorld, ObjectNormal>);
static_assert(Composable<ObjectToWorld, WorldToCamera>);
static_assert(Appliable<DomeToLight, DomeVector>);

// Two points do not add, since their sum depends on where the origin is.
static_assert(!Addable<WorldPoint, WorldPoint>);
// A vector does not take a point away.
static_assert(!Subtractable<WorldVector, WorldPoint>);

// Nothing crosses two spaces.
static_assert(!Subtractable<WorldPoint, ObjectPoint>);
static_assert(!Addable<WorldPoint, ObjectVector>);
static_assert(!Addable<WorldVector, ObjectVector>);
static_assert(!Dottable<WorldVector, ObjectVector>);
static_assert(!Dottable<WorldNormal, ObjectVector>);
static_assert(!std::is_convertible_v<ObjectPoint, WorldPoint>);
static_assert(!std::is_constructible_v<WorldPoint, ObjectPoint>);
// A vector of dome space, the frame of a dome light's texture, is not a
// vector of light space.
static_assert(!Addable<DomeVector, LightVector>);
static_assert(!Dottable<DomeVector, LightVector>);
static_assert(!std::is_convertible_v<DomeVector, LightVector>);

// A transform applies only to values of the space it starts from, and
// composes only with one that starts where it ends.
static_assert(!Appliable<ObjectToWorld, WorldPoint>);
static_assert(!Appliable<ObjectToWorld, WorldVector>);
static_assert(!Appliable<ObjectToWorld, WorldNormal>);
static_assert(!Composable<WorldToCamera, ObjectToWorld>);
static_assert(!std::is_convertible_v<ObjectToWorld, WorldToCamera>);
static_assert(!Appliable<DomeToLight, LightVector>);

// A normal is not a vector. It adds to nothing, and is not taken for a
// vector.
static_assert(!Addable<WorldPoint, WorldNormal>);
static_assert(!Addable<WorldNormal, WorldNormal>);
static_assert(!Addable<WorldVector, WorldNormal>);
static_assert(!std::is_convertible_v<WorldNormal, WorldVector>);
static_assert(!std::is_constructible_v<WorldVector, WorldNormal>);

// A change of precision is explicit, and keeps the space. A transform
// applies only to values of its own precision.
static_assert(!std::is_convertible_v<Pointd<World>, WorldPoint>);
static_assert(std::is_constructible_v<WorldPoint, Pointd<World>>);
static_assert(!std::is_constructible_v<WorldPoint, Pointd<Object>>);
static_assert(!Appliable<ObjectToWorld, Pointd<Object>>);
static_assert(!Addable<WorldPoint, Vectord<World>>);

// The operations of points and vectors give the values worked by hand.
// From (1, 2, 3) to (4, 6, 3) is the vector (3, 4, 0), of length 5.
TEST(SpacesTest, ComputesTheAlgebraOfPointsAndVectors) {
  const WorldPoint from(1.0F, 2.0F, 3.0F);
  const WorldPoint to(4.0F, 6.0F, 3.0F);
  const WorldVector offset = to - from;
  EXPECT_EQ(offset, WorldVector(3.0F, 4.0F, 0.0F));
  EXPECT_EQ(from + offset, to);
  EXPECT_EQ(to - offset, from);
  EXPECT_EQ(offset + offset, 2.0F * offset);
  EXPECT_EQ(offset - offset, WorldVector());
  EXPECT_EQ(-offset, offset * -1.0F);
  EXPECT_FLOAT_EQ(Length(offset), 5.0F);
  EXPECT_FLOAT_EQ(Dot(offset, WorldVector(1.0F, 1.0F, 1.0F)), 7.0F);
  EXPECT_EQ(Cross(WorldVector(1.0F, 0.0F, 0.0F), WorldVector(0.0F, 1.0F, 0.0F)),
            WorldVector(0.0F, 0.0F, 1.0F));
  EXPECT_EQ(Normalized(offset).direction.AsVector(),
            WorldVector(0.6F, 0.8F, 0.0F));
}

// Lerp gives a point on the straight line between two points. Its ends are the
// points themselves. A quarter of the way from (1, 2, 3) to (5, 6, −1) is
// (2, 3, 2).
TEST(SpacesTest, InterpolatesBetweenPoints) {
  const WorldPoint from(1.0F, 2.0F, 3.0F);
  const WorldPoint to(5.0F, 6.0F, -1.0F);
  EXPECT_EQ(Lerp(from, to, 0.0F), from);
  EXPECT_EQ(Lerp(from, to, 1.0F), to);
  EXPECT_EQ(Lerp(from, to, 0.25F), WorldPoint(2.0F, 3.0F, 2.0F));
}

// A normal is of unit length, whatever the length of the vector it is made
// along. Its dot product with a vector is how far the vector goes along the
// normal. So the normal along (0, 3, 4) gives 5, the length of that vector.
TEST(SpacesTest, KeepsANormalOfUnitLength) {
  const WorldNormal normal = WorldNormal::Along(WorldVector(0.0F, 3.0F, 4.0F));
  EXPECT_FLOAT_EQ(Length(normal.AsVector()), 1.0F);
  EXPECT_FLOAT_EQ(Dot(normal, WorldVector(0.0F, 3.0F, 4.0F)), 5.0F);
  EXPECT_EQ((-normal).AsVector(), -normal.AsVector());
}

// A point or a vector changes precision by an explicit construction, and
// keeps its value. The case goes from double to float and back.
TEST(SpacesTest, ChangesPrecisionOnlyWhenAsked) {
  const Pointd<World> precise(0.5, 0.25, 2.0);
  EXPECT_EQ(WorldPoint(precise), WorldPoint(0.5F, 0.25F, 2.0F));
  EXPECT_EQ(Vectord<World>(WorldVector(1.0F, 2.0F, 3.0F)),
            Vectord<World>(1.0, 2.0, 3.0));
}

#ifndef NDEBUG

// No normal lies along the zero vector, which has no direction. A normal
// is of unit length by invariant. A debug build aborts on the attempt.
TEST(SpacesDeathTest, AbortsOnANormalAlongTheZeroVector) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(static_cast<void>(WorldNormal::Along(WorldVector())),
               "fatal: invariant broken: .*not zero");
}

#endif

}  // namespace
}  // namespace umbra::base::math
