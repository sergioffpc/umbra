// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the transforms of include/umbra/math/transform.h on values worked
// by hand: a point takes the translation and a vector does not; a normal
// stays perpendicular to its surface under a non-uniform scale, where the
// same numbers carried as a vector would tilt off it, and stays defined
// under a transform that flattens space onto a plane; transforms compose
// left to right; the inverse undoes; the numbers come out row by row.
//
// And, as a property test over every invertible transform and point of the
// domains of tests/math/property_domains.h, that the inverse undoes within
// a bound in ulps: a transform composed with its inverse returns the point.
// That is what an inverse is, and every ray a device carries into an
// instance's space and every hit it carries back out relies on it; a bound
// broken by more than rounding would be an inverse computed wrong, or a
// point that comes back somewhere else.

#include "umbra/math/transform.h"

#include <Imath/ImathMatrix.h>
#include <Imath/ImathVec.h>
#include <fuzztest/fuzztest.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "property_domains.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

using ObjectToWorld = Transformd<Object, World>;

// The transform that scales by `scale`, then translates by `offset`.
ObjectToWorld ScaleThenTranslate(const Imath::V3d& scale,
                                 const Imath::V3d& offset) {
  Imath::M44d matrix;
  matrix.setScale(scale);
  matrix.x[3][0] = offset.x;
  matrix.x[3][1] = offset.y;
  matrix.x[3][2] = offset.z;
  return ObjectToWorld::FromImath(matrix);
}

// Expects `actual` to equal `expected` within double rounding.
template <typename Value>
void ExpectNear(const Value& actual, const Imath::V3d& expected) {
  const Imath::V3d numbers = actual.ToImath();
  EXPECT_NEAR(numbers.x, expected.x, 1e-12);
  EXPECT_NEAR(numbers.y, expected.y, 1e-12);
  EXPECT_NEAR(numbers.z, expected.z, 1e-12);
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
  ExpectNear(transform(Normald<Object>::Along({0.0, 0.0, 1.0})),
             {0.0, 0.0, 1.0});
}

TEST(TransformTest, ComposesLeftToRight) {
  const ObjectToWorld object_to_world =
      ScaleThenTranslate({2.0, 2.0, 2.0}, {1.0, 0.0, 0.0});
  Imath::M44d translate;
  translate.setTranslation(Imath::V3d(0.0, 0.0, -5.0));
  const auto world_to_camera = Transformd<World, Camera>::FromImath(translate);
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
  ExpectNear(inverse(transform(point)), point.ToImath());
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
  EXPECT_EQ(identity.ToImath(), Imath::M44f());
  const Transformf<Object, World> narrowed{ObjectToWorld()};
  EXPECT_EQ(narrowed.ToImath(), Imath::M44f());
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
