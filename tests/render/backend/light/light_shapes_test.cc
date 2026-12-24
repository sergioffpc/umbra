// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the light shapes' ray intersection (see
// include/umbra/render/backend/light/light_shapes.h).
//
// An intersection is right when it returns the nearest hit within the ray's
// range, counts every boundary as a hit, and keeps its digits. So the tests aim
// rays whose hits are known exactly:
//
// - at the near side, and from inside to the far side;
// - along the edge of a sphere or a cylinder, which the ray touches at one
//   point. The two hits are then one, and rounding could easily lose it;
// - just outside, beyond the range, and past t_min;
// - with a direction of length 2, which halves t, since t counts lengths of
//   the direction;
// - from 10⁴ m at a sphere of 1 cm, where b² and a·c are so nearly equal that
//   their difference in float is wrong;
// - from as far at shapes of 0.1 mm, where the hit point rounds to the center.
//
// The normals point outward on a sphere and a cylinder. They point to −Z on a
// rect and a disk, from either side. A miss's normal has unit length too, as
// every normal has, though nothing reads it. A shape of radius 0 has no
// surface, and no ray meets it. Not even a ray through its center meets it,
// where its normal would be zero.

#include "umbra/render/backend/light/light_shapes.h"

#include <gtest/gtest.h>

#include <array>

#include "umbra/base/math/box.h"
#include "umbra/base/math/ray.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::render::backend::light {
namespace {

// A length of a shape.
using Meters = base::quantity::Meters<float>;
// How far along a ray a point lies.
using RayParameter = base::math::RayParameter<float>;

// A sphere of radius 1 m.
constexpr LightShape kSphere{.kind = LightShapeKind::kSphere,
                             .radius = Meters(1.0F)};
// A rect 2 m wide along X and 1 m high along Y.
constexpr LightShape kRect{
    .kind = LightShapeKind::kRect,
    .width = Meters(2.0F),
    .height = Meters(1.0F),
};
// A disk of radius 1 m.
constexpr LightShape kDisk{.kind = LightShapeKind::kDisk,
                           .radius = Meters(1.0F)};
// A cylinder of radius 0.5 m, from x = −1 to x = 1.
constexpr LightShape kCylinder{
    .kind = LightShapeKind::kCylinder,
    .radius = Meters(0.5F),
    .length = Meters(2.0F),
};

// Returns a ray from `origin` along `direction`, over every parameter ahead.
ShapeRay RayFrom(const base::math::Pointf<base::math::Light>& origin,
                 const base::math::Vectorf<base::math::Light>& direction) {
  return {
      .origin = origin,
      .direction = direction,
      .t_min = RayParameter(0.0F),
      .t_max = kNoHit,
  };
}

// Unit directions along the light's axes.
constexpr base::math::Vectorf<base::math::Light> kAlongX{1.0F, 0.0F, 0.0F};
// See kAlongX.
constexpr base::math::Vectorf<base::math::Light> kAlongZ{0.0F, 0.0F, 1.0F};
// See kAlongX.
constexpr base::math::Vectorf<base::math::Light> kAgainstZ{0.0F, 0.0F, -1.0F};

// Expects the normal of `hit` to equal `normal` within float rounding.
void ExpectNormal(const ShapeHit& hit, const std::array<float, 3>& normal) {
  const base::math::Vectorf<base::math::Light> actual = hit.normal.AsVector();
  EXPECT_FLOAT_EQ(actual.x(), normal.at(0));
  EXPECT_FLOAT_EQ(actual.y(), normal.at(1));
  EXPECT_FLOAT_EQ(actual.z(), normal.at(2));
}

// A miss has a normal of unit length, as every normal has. Its parameter tells
// it is a miss, and its normal is a placeholder.
TEST(ShapeHitTest, AMissHasANormalOfUnitLength) {
  EXPECT_FLOAT_EQ(base::math::Length(ShapeHit{}.normal.AsVector()), 1.0F);
  const ShapeHit miss =
      Intersect(kSphere, RayFrom({2.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_FALSE(IsHit(miss));
  EXPECT_FLOAT_EQ(base::math::Length(miss.normal.AsVector()), 1.0F);
}

// A ray from outside meets the sphere's near side. From 5 m, a sphere of 1 m
// is met at t = 4, with the normal toward the ray.
TEST(IntersectSphereTest, MeetsItsNearSide) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 4.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

// A ray from inside meets the far side. From the center, it meets the sphere
// at t = 1, with the normal outward.
TEST(IntersectSphereTest, MeetsItsFarSideFromInside) {
  const ShapeHit hit = Intersect(
      kSphere, RayFrom(base::math::Pointf<base::math::Light>(), kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 1.0F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

// t counts lengths of the direction. So a direction twice as long halves t.
TEST(IntersectSphereTest, TakesTheLengthOfTheDirection) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, {0.0F, 0.0F, 2.0F}));

  EXPECT_FLOAT_EQ(hit.parameter.Value(), 2.0F);
}

// A sphere includes its boundary. A ray that grazes it at x = 1 meets it at
// the tangent, with the normal along X.
TEST(IntersectSphereTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({1.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {1.0F, 0.0F, 0.0F});
}

// A ray 1 mm outside the sphere misses it.
TEST(IntersectSphereTest, MissesARayJustOutside) {
  EXPECT_FALSE(
      IsHit(Intersect(kSphere, RayFrom({1.001F, 0.0F, -5.0F}, kAlongZ))));
}

// A sphere of radius 0 has no surface, so no ray meets it. The case is a ray
// through its center, where the outward normal would be the zero vector.
TEST(IntersectSphereTest, NeverMeetsASphereOfNoRadius) {
  constexpr LightShape kPoint{.kind = LightShapeKind::kSphere,
                              .radius = Meters(0.0F)};

  EXPECT_FALSE(IsHit(Intersect(kPoint, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ))));
}

// The discriminant from the closest point keeps its precision far away. The
// case is a 1 cm sphere from 10 km. There b² and ac are about 10⁸ and differ
// by 10⁻⁴, below float's resolution.
TEST(IntersectSphereTest, KeepsItsPrecisionFarAway) {
  constexpr LightShape kSmall{
      .kind = LightShapeKind::kSphere,
      .radius = Meters(0.01F),
  };

  const ShapeHit hit =
      Intersect(kSmall, RayFrom({0.0F, 0.0F, -1.0e4F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_NEAR(hit.parameter.Value(), 1.0e4F - 0.01F, 1.0e-3F);
}

// The normal of a small shape far away still faces the ray. The cases are a
// sphere and a cylinder of 0.1 mm from 10 km, where a float steps by 1 mm.
// There o + t·d rounds to their center, whose vector has no direction.
TEST(IntersectTest, KeepsTheNormalOfASmallShapeFarAway) {
  constexpr LightShape kSmallSphere{
      .kind = LightShapeKind::kSphere,
      .radius = Meters(1.0e-4F),
  };
  constexpr LightShape kSmallCylinder{
      .kind = LightShapeKind::kCylinder,
      .radius = Meters(1.0e-4F),
      .length = Meters(2.0F),
  };
  const ShapeRay ray = RayFrom({0.0F, 0.0F, -1.0e4F}, kAlongZ);

  for (const LightShape& shape : {kSmallSphere, kSmallCylinder}) {
    const ShapeHit hit = Intersect(shape, ray);
    ASSERT_TRUE(IsHit(hit));
    ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
  }
}

// A ray meets nothing beyond its range. A t_max of 3.9 stops short of the
// sphere at t = 4.
TEST(IntersectSphereTest, MeetsNothingBeyondTheRaysRange) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_max = RayParameter(3.9F);

  EXPECT_FALSE(IsHit(Intersect(kSphere, ray)));
}

// The hit is the first root past t_min. With t_min past the near side, the far
// root is the hit.
TEST(IntersectSphereTest, MeetsTheFarSideBeyondTheRaysStart) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_min = RayParameter(4.5F);

  EXPECT_FLOAT_EQ(Intersect(kSphere, ray).parameter.Value(), 6.0F);
}

// A rect's normal is −Z, the side it emits from, whichever side the ray comes
// from.
TEST(IntersectRectTest, FacesItsEmittingSideFromEitherSide) {
  const ShapeHit above =
      Intersect(kRect, RayFrom({0.0F, 0.0F, 5.0F}, kAgainstZ));
  const ShapeHit below =
      Intersect(kRect, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  EXPECT_FLOAT_EQ(above.parameter.Value(), 5.0F);
  ExpectNormal(above, {0.0F, 0.0F, -1.0F});
  EXPECT_FLOAT_EQ(below.parameter.Value(), 5.0F);
  ExpectNormal(below, {0.0F, 0.0F, -1.0F});
}

// A rect is met within its width and its height only. Rays 1 cm inside its
// corner hit, and rays 1 cm beyond each edge miss.
TEST(IntersectRectTest, KeepsToItsWidthAndHeight) {
  EXPECT_TRUE(
      IsHit(Intersect(kRect, RayFrom({0.99F, 0.49F, 5.0F}, kAgainstZ))));
  EXPECT_FALSE(
      IsHit(Intersect(kRect, RayFrom({1.01F, 0.0F, 5.0F}, kAgainstZ))));
  EXPECT_FALSE(
      IsHit(Intersect(kRect, RayFrom({0.0F, 0.51F, 5.0F}, kAgainstZ))));
}

// A ray in the rect's plane never meets it.
TEST(IntersectRectTest, MissesARayInItsPlane) {
  EXPECT_FALSE(IsHit(Intersect(kRect, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

// A ray almost in the plane still meets the rect. The ray crosses the plane at
// the rect's center, 5 m away.
TEST(IntersectRectTest, MeetsAGrazingRayAtItsCenter) {
  const ShapeHit hit =
      Intersect(kRect, RayFrom({-5.0F, 0.0F, 0.001F}, {1.0F, 0.0F, -0.0002F}));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_NEAR(hit.parameter.Value(), 5.0F, 1.0e-3F);
}

// A disk includes its rim. A ray at x = 1 meets the disk of radius 1, with the
// normal −Z.
TEST(IntersectDiskTest, IncludesItsRim) {
  const ShapeHit hit = Intersect(kDisk, RayFrom({1.0F, 0.0F, 5.0F}, kAgainstZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

// A ray beyond the radius misses the disk, though it lies within the disk's
// box.
TEST(IntersectDiskTest, MissesBeyondItsRadius) {
  EXPECT_FALSE(
      IsHit(Intersect(kDisk, RayFrom({0.75F, 0.75F, 5.0F}, kAgainstZ))));
}

// A ray in the disk's plane never meets it.
TEST(IntersectDiskTest, MissesARayInItsPlane) {
  EXPECT_FALSE(IsHit(Intersect(kDisk, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

// A ray across the axis meets the cylinder's side. It meets it at
// 5 − R = 4.5 m, with the normal outward.
TEST(IntersectCylinderTest, MeetsItsSide) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 4.5F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

// A ray 1 cm beyond an end of the cylinder misses it.
TEST(IntersectCylinderTest, MissesBeyondItsEnds) {
  EXPECT_FALSE(
      IsHit(Intersect(kCylinder, RayFrom({1.01F, 0.0F, -5.0F}, kAlongZ))));
}

// The cylinder is open, so a ray can meet its inside. The ray enters by the
// end at x = −1, and meets the side from within.
TEST(IntersectCylinderTest, MeetsItsInsideThroughAnOpenEnd) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({-3.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.2F}));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 2.5F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

// A cylinder of radius 0 has no side, so no ray meets it. The case is a ray
// across its axis.
TEST(IntersectCylinderTest, NeverMeetsACylinderOfNoRadius) {
  constexpr LightShape kLine{
      .kind = LightShapeKind::kCylinder,
      .radius = Meters(0.0F),
      .length = Meters(2.0F),
  };

  EXPECT_FALSE(IsHit(Intersect(kLine, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ))));
}

// A ray parallel to the axis never meets the side, nor the missing caps.
TEST(IntersectCylinderTest, MissesARayAlongItsAxis) {
  EXPECT_FALSE(
      IsHit(Intersect(kCylinder, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

// A cylinder includes its boundary. A ray that grazes it at y = 0.5 meets it
// at the tangent, with the normal along Y.
TEST(IntersectCylinderTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.5F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {0.0F, 1.0F, 0.0F});
}

// The box of each shape is tight. A rect's box is flat in Z.
TEST(BoundsOfTest, BoundsEachShape) {
  const base::math::Boxf<base::math::Light> cylinder = BoundsOf(kCylinder);

  EXPECT_FLOAT_EQ(cylinder.Min().x(), -1.0F);
  EXPECT_FLOAT_EQ(cylinder.Max().y(), 0.5F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).Max().x(), 1.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).Max().z(), 0.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kSphere).Min().z(), -1.0F);
}

}  // namespace
}  // namespace umbra::render::backend::light
