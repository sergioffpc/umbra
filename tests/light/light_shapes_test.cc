// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the light shapes' ray intersection (see
// include/umbra/light/light_shapes.h).
//
// An intersection is right when it returns the nearest root within the
// ray's range, includes every boundary, and keeps its precision. So the
// tests aim rays whose hits are known exactly: at the near side, from
// inside to the far side, at the tangent (Δ = 0, the root a precision
// trick most easily breaks), just outside, beyond the range and past
// t_min; with a direction of length 2, which must halve the distance, since
// t is in units of the direction; and from 10⁴ m at a sphere of 1 cm, where
// computing the discriminant as b² − ac would cancel to nothing in float,
// and from as far at shapes of 0.1 mm, where the hit point would.
// The normals are checked to point outwards on a sphere and a cylinder and
// to −Z on a rect and a disk, from either side. A miss's normal, which
// nothing reads, is checked to be of unit length all the same, as every
// normal is; and a shape of radius 0, which has no surface, is never met,
// not even by a ray through its center, where its normal would be zero.

#include "umbra/light/light_shapes.h"

#include <gtest/gtest.h>

#include <array>

#include "umbra/core/quantity.h"
#include "umbra/math/box.h"
#include "umbra/math/ray.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::light {
namespace {

// A length of a shape.
using Meters = core::Meters<float>;
// How far along a ray a point lies.
using RayParameter = math::RayParameter<float>;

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

// A ray from `origin` along `direction`, over every parameter ahead.
ShapeRay RayFrom(const math::Pointf<math::Light>& origin,
                 const math::Vectorf<math::Light>& direction) {
  return {
      .origin = origin,
      .direction = direction,
      .t_min = RayParameter(0.0F),
      .t_max = kNoHit,
  };
}

// Unit directions along the light's axes.
constexpr math::Vectorf<math::Light> kAlongX{1.0F, 0.0F, 0.0F};
// See kAlongX.
constexpr math::Vectorf<math::Light> kAlongZ{0.0F, 0.0F, 1.0F};
// See kAlongX.
constexpr math::Vectorf<math::Light> kAgainstZ{0.0F, 0.0F, -1.0F};

// Expects the normal of `hit` to equal `normal` within float rounding.
void ExpectNormal(const ShapeHit& hit, const std::array<float, 3>& normal) {
  const math::Vectorf<math::Light> actual = hit.normal.AsVector();
  EXPECT_FLOAT_EQ(actual.x(), normal.at(0));
  EXPECT_FLOAT_EQ(actual.y(), normal.at(1));
  EXPECT_FLOAT_EQ(actual.z(), normal.at(2));
}

// A miss is told by its parameter; its normal is a placeholder, of unit
// length as every normal is.
TEST(ShapeHitTest, AMissHasANormalOfUnitLength) {
  EXPECT_FLOAT_EQ(math::Length(ShapeHit{}.normal.AsVector()), 1.0F);
  const ShapeHit miss =
      Intersect(kSphere, RayFrom({2.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_FALSE(IsHit(miss));
  EXPECT_FLOAT_EQ(math::Length(miss.normal.AsVector()), 1.0F);
}

TEST(IntersectSphereTest, MeetsItsNearSide) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 4.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectSphereTest, MeetsItsFarSideFromInside) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom(math::Pointf<math::Light>(), kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 1.0F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

// A direction twice as long halves the parameter: t counts lengths of it.
TEST(IntersectSphereTest, TakesTheLengthOfTheDirection) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({0.0F, 0.0F, -5.0F}, {0.0F, 0.0F, 2.0F}));

  EXPECT_FLOAT_EQ(hit.parameter.Value(), 2.0F);
}

TEST(IntersectSphereTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kSphere, RayFrom({1.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {1.0F, 0.0F, 0.0F});
}

TEST(IntersectSphereTest, MissesARayJustOutside) {
  EXPECT_FALSE(
      IsHit(Intersect(kSphere, RayFrom({1.001F, 0.0F, -5.0F}, kAlongZ))));
}

// A sphere of radius 0 has no surface: a ray through its center, where
// the outward normal would be the zero vector, does not meet it.
TEST(IntersectSphereTest, NeverMeetsASphereOfNoRadius) {
  constexpr LightShape kPoint{.kind = LightShapeKind::kSphere,
                              .radius = Meters(0.0F)};

  EXPECT_FALSE(IsHit(Intersect(kPoint, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ))));
}

// A 1 cm sphere from 10 km: b² and ac are about 10⁸ and differ by 10⁻⁴,
// below float's resolution there; the discriminant from the closest point
// still finds the hit.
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

// A sphere and a cylinder of 0.1 mm from 10 km, where a float steps by 1 mm:
// o + t·d rounds to their center, whose vector has no direction, and the
// normal still faces the ray.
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

TEST(IntersectSphereTest, MeetsNothingBeyondTheRaysRange) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_max = RayParameter(3.9F);

  EXPECT_FALSE(IsHit(Intersect(kSphere, ray)));
}

// With t_min past the near side, the far root is the hit.
TEST(IntersectSphereTest, MeetsTheFarSideBeyondTheRaysStart) {
  ShapeRay ray = RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ);
  ray.t_min = RayParameter(4.5F);

  EXPECT_FLOAT_EQ(Intersect(kSphere, ray).parameter.Value(), 6.0F);
}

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

// A ray almost in the plane, which crosses it at the center 5 m away.
TEST(IntersectRectTest, MeetsAGrazingRayAtItsCenter) {
  const ShapeHit hit =
      Intersect(kRect, RayFrom({-5.0F, 0.0F, 0.001F}, {1.0F, 0.0F, -0.0002F}));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_NEAR(hit.parameter.Value(), 5.0F, 1.0e-3F);
}

TEST(IntersectDiskTest, IncludesItsRim) {
  const ShapeHit hit = Intersect(kDisk, RayFrom({1.0F, 0.0F, 5.0F}, kAgainstZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {0.0F, 0.0F, -1.0F});
}

TEST(IntersectDiskTest, MissesBeyondItsRadius) {
  EXPECT_FALSE(
      IsHit(Intersect(kDisk, RayFrom({0.75F, 0.75F, 5.0F}, kAgainstZ))));
}

TEST(IntersectDiskTest, MissesARayInItsPlane) {
  EXPECT_FALSE(IsHit(Intersect(kDisk, RayFrom({-5.0F, 0.0F, 0.0F}, kAlongX))));
}

// A ray across the axis meets the side at 5 − R = 4.5 m, normal outwards.
TEST(IntersectCylinderTest, MeetsItsSide) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.0F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 4.5F);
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
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 2.5F);
  ExpectNormal(hit, {0.0F, 0.0F, 1.0F});
}

// A cylinder of radius 0 has no side: a ray across its axis does not
// meet it.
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

TEST(IntersectCylinderTest, MeetsAGrazingRayAtItsTangent) {
  const ShapeHit hit =
      Intersect(kCylinder, RayFrom({0.0F, 0.5F, -5.0F}, kAlongZ));

  ASSERT_TRUE(IsHit(hit));
  EXPECT_FLOAT_EQ(hit.parameter.Value(), 5.0F);
  ExpectNormal(hit, {0.0F, 1.0F, 0.0F});
}

// The boxes are tight: a rect's is flat in Z.
TEST(BoundsOfTest, BoundsEachShape) {
  const math::Boxf<math::Light> cylinder = BoundsOf(kCylinder);

  EXPECT_FLOAT_EQ(cylinder.Min().x(), -1.0F);
  EXPECT_FLOAT_EQ(cylinder.Max().y(), 0.5F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).Max().x(), 1.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kRect).Max().z(), 0.0F);
  EXPECT_FLOAT_EQ(BoundsOf(kSphere).Min().z(), -1.0F);
}

}  // namespace
}  // namespace umbra::light
