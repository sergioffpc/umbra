// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors

#include "umbra/device/light_shapes.h"

#include <Imath/ImathBox.h>
#include <Imath/ImathVec.h>
#include <gtest/gtest.h>

namespace umbra::device {
namespace {

constexpr LightShape kSphere{.kind = LightShapeKind::kSphere, .radius = 1.0F};
constexpr LightShape kRect{
    .kind = LightShapeKind::kRect,
    .width = 2.0F,
    .height = 1.0F,
};
constexpr LightShape kDisk{.kind = LightShapeKind::kDisk, .radius = 1.0F};
constexpr LightShape kCylinder{
    .kind = LightShapeKind::kCylinder,
    .radius = 0.5F,
    .length = 2.0F,
};

// A ray from `origin` along `direction`, over every distance ahead.
ShapeRay RayFrom(const Imath::V3f& origin, const Imath::V3f& direction) {
  return {
      .origin = origin,
      .direction = direction,
      .t_min = 0.0F,
      .t_max = kNoHit,
  };
}

constexpr Imath::V3f kAlongX{1.0F, 0.0F, 0.0F};
constexpr Imath::V3f kAlongZ{0.0F, 0.0F, 1.0F};
constexpr Imath::V3f kAgainstZ{0.0F, 0.0F, -1.0F};

void ExpectNormal(const ShapeHit& hit, const Imath::V3f& normal) {
  EXPECT_FLOAT_EQ(hit.normal.x, normal.x);
  EXPECT_FLOAT_EQ(hit.normal.y, normal.y);
  EXPECT_FLOAT_EQ(hit.normal.z, normal.z);
}

TEST(IntersectSphereTest, MeetsItsNearSide) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 4.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectSphereTest, MeetsItsFarSideFromInside) {
  const ShapeHit hit = Intersect(kSphere, RayFrom(Imath::V3f(0.0F), kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 1.0F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

TEST(IntersectSphereTest, TakesTheLengthOfTheDirection) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, {0.0F, 0.0F, 2.0F}));

  EXPECT_FLOAT_EQ(hit.distance, 2.0F);
}

TEST(IntersectSphereTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({1.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 5.0F);
  ExpectNormal(hit, {1.0F, 0.0F, 0.0F});
}

TEST(IntersectSphereTest, MissesARayJustOutside) {
  EXPECT_FALSE(
      IsHit(Intersect(kSphere, RayFrom({1.001F, 0.0F, -5.0F}, kAlongZ))));
}

TEST(IntersectSphereTest, KeepsItsPrecisionFarAway) {
  constexpr LightShape kSmall{
      .kind = LightShapeKind::kSphere,
      .radius = 0.01F,
  };

  const ShapeHit hit =
      Intersect(kSmall, RayFrom({0.0F, 0.0F, -1.0e4F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_NEAR(hit.distance, 1.0e4F - 0.01F, 1.0e-3F);
}

TEST(IntersectSphereTest, MeetsNothingBeyondTheRaysRange) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_max = 3.9F;

  EXPECT_FALSE(IsHit(Intersect(kSphere, ray)));
}

TEST(IntersectSphereTest, MeetsTheFarSideBeyondTheRaysStart) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_min = 4.5F;

  EXPECT_FLOAT_EQ(Intersect(kSphere, ray).distance, 6.0F);
}

TEST(IntersectRectTest, FacesItsEmittingSideFromEitherSide) {
  const ShapeHit above =
      Intersect(kRect, RayFrom({0.0F, 0.0F, 5.0F}, kAgainstZ));
  const ShapeHit below =
      Intersect(kRect, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  EXPECT_FLOAT_EQ(above.distance, 5.0F);
  ExpectNormal(above, {0.0F, 0.0F, -1.0F});
  EXPECT_FLOAT_EQ(below.distance, 5.0F);
  ExpectNormal(below, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectRectTest, KeepsToItsWidthAndHeight) {
  EXPECT_TRUE(
      IsHit(Intersect(kRect, RayFrom({0.99F, 0.49F, 5.0F}, kAgainstZ))));
  EXPECT_FALSE(
      IsHit(Intersect(kRect, RayFrom({1.01F, 0.0F, 5.0F}, kAgainstZ))));
  EXPECT_FALSE(
      IsHit(Intersect(kRect, RayFrom({0.0F, 0.51F, 5.0F}, kAgainstZ))));
}

TEST(IntersectRectTest, MissesARayInItsPlane) {
  EXPECT_FALSE(IsHit(Intersect(kRect, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

TEST(IntersectRectTest, MeetsAGrazingRayAtItsCenter) {
  const ShapeHit hit =
      Intersect(kRect, RayFrom({-5.0F, 0.0F, 0.001F}, {1.0F, 0.0F, -0.0002F}));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_NEAR(hit.distance, 5.0F, 1.0e-3F);
}

TEST(IntersectDiskTest, IncludesItsRim) {
  const ShapeHit hit = Intersect(kDisk, RayFrom({1.0F, 0.0F, 5.0F}, kAgainstZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 5.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectDiskTest, MissesBeyondItsRadius) {
  EXPECT_FALSE(
      IsHit(Intersect(kDisk, RayFrom({0.75F, 0.75F, 5.0F}, kAgainstZ))));
}

TEST(IntersectDiskTest, MissesARayInItsPlane) {
  EXPECT_FALSE(IsHit(Intersect(kDisk, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

TEST(IntersectCylinderTest, MeetsItsSide) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 4.5F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectCylinderTest, MissesBeyondItsEnds) {
  EXPECT_FALSE(
      IsHit(Intersect(kCylinder, RayFrom({1.01F, 0.0F, -5.0F}, kAlongZ))));
}

TEST(IntersectCylinderTest, MeetsItsInsideThroughAnOpenEnd) {
  // The ray enters by the end at x = -1, and meets the side from within.
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({-3.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.2F}));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 2.5F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

TEST(IntersectCylinderTest, MissesARayAlongItsAxis) {
  EXPECT_FALSE(
      IsHit(Intersect(kCylinder, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

TEST(IntersectCylinderTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.5F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.distance, 5.0F);
  ExpectNormal(hit, {0.0F, 1.0F, 0.0F});
}

TEST(BoundsOfTest, BoundsEachShape) {
  const Imath::Box3f cylinder = BoundsOf(kCylinder);

  EXPECT_FLOAT_EQ(cylinder.min.x, -1.0F);
  EXPECT_FLOAT_EQ(cylinder.max.y, 0.5F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).max.x, 1.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).max.z, 0.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kSphere).min.z, -1.0F);
}

}  // namespace
}  // namespace umbra::device
