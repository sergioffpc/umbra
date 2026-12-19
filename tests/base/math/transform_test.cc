// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the transforms of include/umbra/base/math/transform.h on values worked
// by hand:
//
// - A point takes the translation, and a vector does not.
// - A normal stays perpendicular to its surface under a non-uniform scale.
//   The same numbers, carried as a vector, tilt off the surface.
// - A normal stays defined under a transform that flattens space onto a
//   plane.
// - Transforms compose left to right, and the inverse undoes.
// - A transform interpolates number by number.
// - The numbers come out row by row, and go in the same way.
// - A translation, a scale and Euler angles build the transforms they name.
// - The determinant is that of the linear part.
// - The image of a box bounds the images of its corners.
// - Areas and solid angles grow as worked by hand for known shapes.
// - The solid angles over all directions add up to the sphere's 4π. An
//   invertible transform maps the sphere of directions onto itself.
//
// A property test covers every invertible transform and point of the
// domains in tests/base/math/property_domains.h. It checks that the inverse
// takes the image of a point back to the point, within a bound in ulps.
// Every ray a device carries into an instance's space relies on this, and
// so does every hit it carries back out. A miss larger than rounding means
// an inverse computed wrong.

#include "umbra/base/math/transform.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "property_domains.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::math {
namespace {

using ObjectToWorld = Transformd<Object, World>;

// A quarter turn.
constexpr quantity::Radians<double> kQuarterTurn(0.5 * std::numbers::pi);

// Gives the transform that scales by `scale`, then translates by `offset`.
ObjectToWorld ScaleThenTranslate(const std::array<double, 3>& scale,
                                 const std::array<double, 3>& offset) {
  const std::array<double, 16> numbers{
      scale.at(0),  0.0,          0.0,          0.0,  //
      0.0,          scale.at(1),  0.0,          0.0,  //
      0.0,          0.0,          scale.at(2),  0.0,  //
      offset.at(0), offset.at(1), offset.at(2), 1.0,
  };
  return ObjectToWorld::FromRows(numbers);
}

// Expects the coordinates of `actual` to equal `expected` within double
// rounding.
template <typename Value>
void ExpectNear(const Value& actual, const std::array<double, 3>& expected) {
  EXPECT_NEAR(actual.x(), expected.at(0), 1e-12);
  EXPECT_NEAR(actual.y(), expected.at(1), 1e-12);
  EXPECT_NEAR(actual.z(), expected.at(2), 1e-12);
}

// A point takes the translation, and a vector does not. Under a scale by
// (2, 3, 4) and a move by (10, 20, 30), the point (1, 1, 1) goes to
// (12, 23, 34). The vector (1, 1, 1) goes to (2, 3, 4).
TEST(TransformTest, TranslatesAPointAndNotAVector) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 4.0}, {10.0, 20.0, 30.0});
  ExpectNear(transform(Pointd<Object>(1.0, 1.0, 1.0)), {12.0, 23.0, 34.0});
  ExpectNear(transform(Vectord<Object>(1.0, 1.0, 1.0)), {2.0, 3.0, 4.0});
}

// A normal stays perpendicular to its surface under a non-uniform scale.
// The case scales y by 4 and carries the plane x + y = 0.
TEST(TransformTest, KeepsANormalPerpendicularUnderANonUniformScale) {
  const ObjectToWorld transform =
      ScaleThenTranslate({1.0, 4.0, 1.0}, {5.0, 0.0, 0.0});
  // The plane x + y = 0 has its normal along (1, 1, 0), and a tangent
  // along (1, −1, 0).
  const Vectord<Object> tangent(1.0, -1.0, 0.0);
  const Normald<Object> normal = Normald<Object>::Along({1.0, 1.0, 0.0});
  const Vectord<World> world_tangent = transform(tangent);
  const Normald<World> world_normal = transform(normal);
  EXPECT_NEAR(Dot(world_normal, world_tangent), 0.0, 1e-12);
  EXPECT_NEAR(Length(world_normal.AsVector()), 1.0, 1e-12);
  // The same numbers, carried as a vector, tilt off the plane.
  EXPECT_GT(std::abs(Dot(transform(normal.AsVector()), world_tangent)), 1.0);
}

// A normal stays defined under a transform with no inverse. The transform
// flattens space onto the plane z = 0, and +Z stays that plane's normal.
TEST(TransformTest, GivesTheNormalOfAPlaneThatSpaceIsFlattenedOnto) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 0.0}, {0.0, 0.0, 0.0});
  ExpectNear(transform(Normald<Object>::Along({0.0, 0.0, 1.0})).AsVector(),
             {0.0, 0.0, 1.0});
}

// Transforms compose left to right, for row vectors. Object to world, then
// world to camera, carries the point (1, 1, 1) to (3, 2, −3).
TEST(TransformTest, ComposesLeftToRight) {
  const ObjectToWorld object_to_world =
      ScaleThenTranslate({2.0, 2.0, 2.0}, {1.0, 0.0, 0.0});
  const auto world_to_camera =
      Transformd<World, Camera>::Translation(0.0, 0.0, -5.0);
  const Transformd<Object, Camera> object_to_camera =
      object_to_world * world_to_camera;
  const Pointd<Object> point(1.0, 1.0, 1.0);
  EXPECT_EQ(object_to_camera(point), world_to_camera(object_to_world(point)));
  ExpectNear(object_to_camera(point), {3.0, 2.0, -3.0});
}

// The inverse carries the image of a point back to the point. The case
// scales by (2, 4, 8) and translates by (1, 2, 3).
TEST(TransformTest, InvertsBackToTheSpaceItStartsFrom) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 4.0, 8.0}, {1.0, 2.0, 3.0});
  const Transformd<World, Object> inverse = Inverse(transform);
  const Pointd<Object> point(0.5, -1.0, 2.0);
  ExpectNear(inverse(transform(point)), {point.x(), point.y(), point.z()});
}

// Lerp interpolates a transform number by number. A quarter of the way
// from no move to a move of 4 along x is a move of 1.
TEST(TransformTest, InterpolatesItsNumbers) {
  const ObjectToWorld start =
      ScaleThenTranslate({1.0, 1.0, 1.0}, {0.0, 0.0, 0.0});
  const ObjectToWorld end =
      ScaleThenTranslate({1.0, 1.0, 1.0}, {4.0, 0.0, 0.0});
  ExpectNear(Lerp(start, end, 0.25)(Pointd<Object>()), {1.0, 0.0, 0.0});
}

// RowMajor gives a transform's numbers row by row, in the precision asked
// for. The translation lies in the last row.
TEST(TransformTest, GivesItsNumbersRowByRow) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0});
  const std::array<float, 16> numbers = RowMajor<float>(transform);
  EXPECT_EQ(numbers, (std::array<float, 16>{2.0F, 0.0F, 0.0F, 0.0F,  //
                                            0.0F, 3.0F, 0.0F, 0.0F,  //
                                            0.0F, 0.0F, 4.0F, 0.0F,  //
                                            5.0F, 6.0F, 7.0F, 1.0F}));
}

// The default transform is the identity, in either precision.
TEST(TransformTest, IsTheIdentityByDefault) {
  const Transformf<World, World> identity;
  const std::array<float, 16> numbers{
      1.0F, 0.0F, 0.0F, 0.0F,  //
      0.0F, 1.0F, 0.0F, 0.0F,  //
      0.0F, 0.0F, 1.0F, 0.0F,  //
      0.0F, 0.0F, 0.0F, 1.0F,
  };
  EXPECT_EQ(identity.Rows(), numbers);
  const Transformf<Object, World> narrowed{ObjectToWorld()};
  EXPECT_EQ(narrowed.Rows(), numbers);
}

// FromRows takes a transform's numbers row by row, and Rows gives them
// back. The case is a scale by (2, 3, 4) and a move by (5, 6, 7).
TEST(TransformTest, IsTheNumbersItIsMadeFromRowByRow) {
  const std::array<double, 16> numbers{
      2.0, 0.0, 0.0, 0.0,  //
      0.0, 3.0, 0.0, 0.0,  //
      0.0, 0.0, 4.0, 0.0,  //
      5.0, 6.0, 7.0, 1.0,
  };
  const ObjectToWorld transform = ObjectToWorld::FromRows(numbers);
  EXPECT_EQ(transform.Rows(), numbers);
  EXPECT_EQ(transform, ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0}));
}

// Translation, Scaling and EulerRotation build the transforms they name.
TEST(TransformTest, TranslatesScalesAndTurns) {
  ExpectNear(ObjectToWorld::Translation(1.0, 2.0, 3.0)(Pointd<Object>()),
             {1.0, 2.0, 3.0});
  ExpectNear(
      ObjectToWorld::Scaling(2.0, 3.0, 4.0)(Vectord<Object>(1.0, 1.0, 1.0)),
      {2.0, 3.0, 4.0});
  // A quarter turn about Z carries +X to +Y, for row vectors.
  ExpectNear(ObjectToWorld::EulerRotation(
                 {}, {}, kQuarterTurn)(Vectord<Object>(1.0, 0.0, 0.0)),
             {0.0, 1.0, 0.0});
}

// The determinant is that of the linear part, and ignores the translation.
// A scale by (2, 3, 4) gives 24, and a mirror of x gives −1.
TEST(TransformTest, GivesTheDeterminantOfItsLinearPart) {
  EXPECT_DOUBLE_EQ(
      Determinant(ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0})), 24.0);
  EXPECT_DOUBLE_EQ(
      Determinant(ScaleThenTranslate({-1.0, 1.0, 1.0}, {0.0, 0.0, 0.0})), -1.0);
}

// AreaScale gives the factor by which a transform grows an area of a given
// normal. Two cases show it:
//
// 1. A scale by (2, 3, 4) carries the unit square of the plane z = 0 to a
//    rectangle of 2 by 3, so the factor is 6.
// 2. A unit square is spanned by (0, 1, 0) and (1, 0, −1)/√2, with normal
//    (1, 0, 1)/√2. A scale by 2 along x makes the second edge
//    (2, 0, −1)/√2. The rectangle then has area √(5/2).
TEST(TransformTest, GivesTheGrowthOfAnArea) {
  EXPECT_DOUBLE_EQ(
      AreaScale(ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0}),
                Normald<Object>::Along({0.0, 0.0, 1.0})),
      6.0);
  EXPECT_DOUBLE_EQ(
      AreaScale(ScaleThenTranslate({2.0, 1.0, 1.0}, {0.0, 0.0, 0.0}),
                Normald<Object>::Along({1.0, 0.0, 1.0})),
      std::sqrt(2.5));
  // A mirror keeps areas, which are never negative.
  EXPECT_DOUBLE_EQ(
      AreaScale(ScaleThenTranslate({-1.0, 1.0, 1.0}, {0.0, 0.0, 0.0}),
                Normald<Object>::Along({1.0, 0.0, 0.0})),
      1.0);
}

// SteradianScale gives the factor by which a transform grows a solid angle
// about a direction. A uniform scale keeps every angle, so its factor is 1.
// A stretch by 2 along z puts the base of a narrow cone about +Z twice as
// far, at the same size. That is a quarter of the solid angle. About +X,
// the stretch keeps the distance and doubles the base.
TEST(TransformTest, GivesTheGrowthOfASolidAngle) {
  const auto up = Directiond<Object>::FromUnit({0.0, 0.0, 1.0});
  const auto right = Directiond<Object>::FromUnit({1.0, 0.0, 0.0});
  const ObjectToWorld larger =
      ScaleThenTranslate({3.0, 3.0, 3.0}, {5.0, 6.0, 7.0});
  EXPECT_DOUBLE_EQ(SteradianScale(larger, up), 1.0);
  const ObjectToWorld stretch =
      ScaleThenTranslate({1.0, 1.0, 2.0}, {0.0, 0.0, 0.0});
  EXPECT_DOUBLE_EQ(SteradianScale(stretch, up), 0.25);
  EXPECT_DOUBLE_EQ(SteradianScale(stretch, right), 2.0);
}

// The images of all directions cover the sphere once. So their grown
// solid angles add up to 4π. The test sums them by the midpoint rule over z
// and the azimuth φ, in which dω = dz dφ. The rows are fine because the
// growth peaks sharply at the poles. The error falls as one over the
// square of the number of rows.
TEST(TransformTest, KeepsTheSolidAngleOfTheSphere) {
  constexpr int kRows = 2000;
  constexpr int kColumns = 100;
  const ObjectToWorld skewed =
      ScaleThenTranslate({1.0, 2.0, 0.5}, {0.0, 0.0, 0.0}) *
      Transformd<World, World>::EulerRotation(
          quantity::Radians<double>(0.3), quantity::Radians<double>(0.7), {});
  double sum = 0.0;
  for (int row = 0; row < kRows; ++row) {
    const double z = (2.0 * (row + 0.5) / kRows) - 1.0;
    const double across = std::sqrt(1.0 - (z * z));
    for (int column = 0; column < kColumns; ++column) {
      const double azimuth = 2.0 * std::numbers::pi * (column + 0.5) / kColumns;
      sum += SteradianScale(skewed, Directiond<Object>::FromUnit(
                                        {across * std::cos(azimuth),
                                         across * std::sin(azimuth), z}));
    }
  }
  const double cell = 4.0 * std::numbers::pi / (kRows * kColumns);
  EXPECT_NEAR(sum * cell, 4.0 * std::numbers::pi, 1e-3);
}

// The image of a box is the box that bounds the images of its corners.
// The case moves a box by a scale and a translation, then turns it a
// quarter about Z.
TEST(TransformTest, BoundsTheImageOfABox) {
  const Boxd<Object> box({0.0, 0.0, 0.0}, {1.0, 2.0, 3.0});
  const Boxd<World> moved =
      ScaleThenTranslate({2.0, 2.0, 2.0}, {1.0, 0.0, 0.0})(box);
  EXPECT_EQ(moved.Min(), Pointd<World>(1.0, 0.0, 0.0));
  EXPECT_EQ(moved.Max(), Pointd<World>(3.0, 4.0, 6.0));
  // A quarter turn about Z gives the box of the turned corners.
  const Boxd<World> turned =
      ObjectToWorld::EulerRotation({}, {}, kQuarterTurn)(box);
  EXPECT_NEAR(turned.Min().x(), -2.0, 1e-12);
  EXPECT_NEAR(turned.Max().y(), 1.0, 1e-12);
}

// The bound on how far a round trip may move a point from where it started.
// It counts ulps of the largest coordinate along the way, per unit of the
// transform's condition number κ. Three sources of error add up:
//
// 1. The forward image rounds every coordinate. Each coordinate is a 3-term
//    dot product and a sum, a few ulps each.
// 2. The inverse's image rounds the same way.
// 3. Imath finds the inverse's numbers by elimination. They are accurate to
//    a few κ ulps. The inverse's image magnifies that error by up to the
//    coordinates' magnitude.
//
// The round trips of the domains stay within 8 such ulps. A bound of 16
// leaves room for another machine's rounding.
constexpr double kRoundTripUlps = 16.0;

// The inverse of `transform` takes the image of `point` back to `point`.
// The tolerance is kRoundTripUlps · κ ulps of the largest coordinate along
// the way.
void ReturnsThePointThroughItsInverse(const ObjectToWorld& transform,
                                      const Pointd<Object>& point) {
  const Pointd<World> image = transform(point);
  const Pointd<Object> returned = Inverse(transform)(image);
  const double largest = std::max(testing::LargestCoordinate(point),
                                  testing::LargestCoordinate(image));
  const double bound = kRoundTripUlps * testing::ConditionNumber(transform) *
                       std::numeric_limits<double>::epsilon() * largest;
  EXPECT_NEAR(returned.x(), point.x(), bound);
  EXPECT_NEAR(returned.y(), point.y(), bound);
  EXPECT_NEAR(returned.z(), point.z(), bound);
}
FUZZ_TEST(TransformTest, ReturnsThePointThroughItsInverse)
    .WithDomains(testing::InvertibleTransforms<Object, World>(),
                 testing::Points<Object>());

}  // namespace
}  // namespace umbra::base::math
