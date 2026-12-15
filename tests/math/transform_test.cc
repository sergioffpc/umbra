// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the transforms of include/umbra/math/transform.h on values worked
// by hand: a point takes the translation and a vector does not; a normal
// stays perpendicular to its surface under a non-uniform scale, where the
// same numbers carried as a vector would tilt off it, and stays defined
// under a transform that flattens space onto a plane; transforms compose
// left to right; the inverse undoes; the numbers come out row by row, and
// go in that way; a translation, a scale and Euler angles build the
// matrices they name; the determinant is its linear part's; the image of a
// box bounds the images of its corners; and areas and solid angles grow as
// the shapes whose images are known do, the solid angles over all directions
// adding up to the sphere's again, since an invertible transform maps the
// sphere of directions onto itself.
//
// And, as a property test over every invertible transform and point of the
// domains of tests/math/property_domains.h, that the inverse undoes within
// a bound in ulps: a transform composed with its inverse returns the point.
// That is what an inverse is, and every ray a device carries into an
// instance's space and every hit it carries back out relies on it; a bound
// broken by more than rounding would be an inverse computed wrong, or a
// point that comes back somewhere else.

#include "umbra/math/transform.h"

#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "property_domains.h"
#include "umbra/core/quantity.h"
#include "umbra/math/box.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

using ObjectToWorld = Transformd<Object, World>;

// A quarter turn.
constexpr core::Radians<double> kQuarterTurn(0.5 * std::numbers::pi);

// The transform that scales by `scale`, then translates by `offset`.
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

// Expects the numbers of `actual` to equal `expected` within double
// rounding.
template <typename Value>
void ExpectNear(const Value& actual, const std::array<double, 3>& expected) {
  EXPECT_NEAR(actual.x(), expected.at(0), 1e-12);
  EXPECT_NEAR(actual.y(), expected.at(1), 1e-12);
  EXPECT_NEAR(actual.z(), expected.at(2), 1e-12);
}

TEST(TransformTest, TranslatesAPointAndNotAVector) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 4.0}, {10.0, 20.0, 30.0});
  ExpectNear(transform(Pointd<Object>(1.0, 1.0, 1.0)), {12.0, 23.0, 34.0});
  ExpectNear(transform(Vectord<Object>(1.0, 1.0, 1.0)), {2.0, 3.0, 4.0});
}

TEST(TransformTest, KeepsANormalPerpendicularUnderANonUniformScale) {
  const ObjectToWorld transform =
      ScaleThenTranslate({1.0, 4.0, 1.0}, {5.0, 0.0, 0.0});
  // The plane x + y = 0: its normal along (1, 1, 0), a tangent along
  // (1, −1, 0).
  const Vectord<Object> tangent(1.0, -1.0, 0.0);
  const Normald<Object> normal = Normald<Object>::Along({1.0, 1.0, 0.0});
  const Vectord<World> world_tangent = transform(tangent);
  const Normald<World> world_normal = transform(normal);
  EXPECT_NEAR(Dot(world_normal, world_tangent), 0.0, 1e-12);
  EXPECT_NEAR(Length(world_normal.AsVector()), 1.0, 1e-12);
  // Carried as a vector, the same numbers tilt off the plane.
  EXPECT_GT(std::abs(Dot(transform(normal.AsVector()), world_tangent)), 1.0);
}

TEST(TransformTest, GivesTheNormalOfAPlaneThatSpaceIsFlattenedOnto) {
  // Flattens space onto the plane z = 0: no inverse, but the plane's
  // normal is still defined.
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 0.0}, {0.0, 0.0, 0.0});
  ExpectNear(transform(Normald<Object>::Along({0.0, 0.0, 1.0})).AsVector(),
             {0.0, 0.0, 1.0});
}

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

TEST(TransformTest, InvertsBackToTheSpaceItStartsFrom) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 4.0, 8.0}, {1.0, 2.0, 3.0});
  const Transformd<World, Object> inverse = Inverse(transform);
  const Pointd<Object> point(0.5, -1.0, 2.0);
  ExpectNear(inverse(transform(point)), {point.x(), point.y(), point.z()});
}

TEST(TransformTest, InterpolatesItsNumbers) {
  const ObjectToWorld start =
      ScaleThenTranslate({1.0, 1.0, 1.0}, {0.0, 0.0, 0.0});
  const ObjectToWorld end =
      ScaleThenTranslate({1.0, 1.0, 1.0}, {4.0, 0.0, 0.0});
  ExpectNear(Lerp(start, end, 0.25)(Pointd<Object>()), {1.0, 0.0, 0.0});
}

TEST(TransformTest, GivesItsNumbersRowByRow) {
  const ObjectToWorld transform =
      ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0});
  const std::array<float, 16> numbers = RowMajor<float>(transform);
  EXPECT_EQ(numbers, (std::array<float, 16>{2.0F, 0.0F, 0.0F, 0.0F,  //
                                            0.0F, 3.0F, 0.0F, 0.0F,  //
                                            0.0F, 0.0F, 4.0F, 0.0F,  //
                                            5.0F, 6.0F, 7.0F, 1.0F}));
}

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

TEST(TransformTest, GivesTheDeterminantOfItsLinearPart) {
  EXPECT_DOUBLE_EQ(
      Determinant(ScaleThenTranslate({2.0, 3.0, 4.0}, {5.0, 6.0, 7.0})), 24.0);
  EXPECT_DOUBLE_EQ(
      Determinant(ScaleThenTranslate({-1.0, 1.0, 1.0}, {0.0, 0.0, 0.0})), -1.0);
}

// A scale of 2, 3 and 4 along the axes carries the unit square of the plane
// z = 0 to a rectangle of 2 by 3. The unit square spanned by (0, 1, 0) and
// (1, 0, −1)/√2, of normal (1, 0, 1)/√2, becomes under a scale of 2 along x
// the rectangle spanned by (0, 1, 0) and (2, 0, −1)/√2, of area √(5/2).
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

// A uniform scale keeps every angle. A stretch by 2 along z puts the base
// of a narrow cone about +Z twice as far, at the same size: a quarter of the
// solid angle. About +X it keeps the distance and doubles the base.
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

// The images of all directions cover the sphere once: the solid angles they
// grow to add up to 4π, here by the midpoint rule over z and the azimuth,
// in which dω = dz dφ. The rows are fine because the growth peaks sharply at
// the poles; their error falls as one over their number squared.
TEST(TransformTest, KeepsTheSolidAngleOfTheSphere) {
  constexpr int kRows = 2000;
  constexpr int kColumns = 100;
  const ObjectToWorld skewed =
      ScaleThenTranslate({1.0, 2.0, 0.5}, {0.0, 0.0, 0.0}) *
      Transformd<World, World>::EulerRotation(core::Radians<double>(0.3),
                                              core::Radians<double>(0.7), {});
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

TEST(TransformTest, BoundsTheImageOfABox) {
  const Boxd<Object> box({0.0, 0.0, 0.0}, {1.0, 2.0, 3.0});
  const Boxd<World> moved =
      ScaleThenTranslate({2.0, 2.0, 2.0}, {1.0, 0.0, 0.0})(box);
  EXPECT_EQ(moved.Min(), Pointd<World>(1.0, 0.0, 0.0));
  EXPECT_EQ(moved.Max(), Pointd<World>(3.0, 4.0, 6.0));
  // A quarter turn about Z: the box of the turned corners.
  const Boxd<World> turned =
      ObjectToWorld::EulerRotation({}, {}, kQuarterTurn)(box);
  EXPECT_NEAR(turned.Min().x(), -2.0, 1e-12);
  EXPECT_NEAR(turned.Max().y(), 1.0, 1e-12);
}

// The bound, in ulps of the largest coordinate a round trip passes through
// and per unit of the transform's condition number κ, on how far the point
// may come back from where it started. The forward image and the inverse's
// image each round every coordinate, a 3-term dot product and a sum, a few
// ulps each, and the inverse's numbers, which Imath finds by elimination,
// are accurate to a few κ ulps, which its image magnifies by up to the
// coordinates' magnitude. The round trips of the domains stay within 8
// such ulps; 16 leave room for another machine's rounding.
constexpr double kRoundTripUlps = 16.0;

// The property: the inverse of `transform` takes the image of `point` back
// to `point`, within kRoundTripUlps times κ in ulps of the largest
// coordinate along the way.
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
}  // namespace umbra::math
