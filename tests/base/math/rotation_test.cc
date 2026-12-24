// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks rotations, held as the four numbers of a quaternion
// (include/umbra/base/math/rotation.h), on values worked by hand:
//
// - A quaternion is brought to length 1 as it is made, so q and 2q are the same
//   rotation.
// - The zero quaternion is the identity.
// - The quarter turn about Z carries +X to +Y, for row vectors. It does so
//   from its quaternion and from its axis and angle.
// - Slerp, the blend of two rotations, gives the eighth turn half-way between
//   no turn and a quarter turn.
// - Slerp goes the shorter way round when the end is given as −q, which is the
//   same rotation as q.

#include "umbra/base/math/rotation.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/trigonometry.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::math {
namespace {

using ObjectToWorld = Rotationd<Object, World>;

// A quarter turn.
constexpr quantity::Radians<double> kQuarterTurn(0.5 * std::numbers::pi);

// Gives the rotation by `angle` about +Z. Its quaternion holds half the angle
// θ, and the axis (0, 0, 1):
//
//   r = cos(θ/2),   (i, j, k) = (0, 0, sin(θ/2))
ObjectToWorld AboutZ(quantity::Radians<double> angle) {
  return ObjectToWorld::OfQuaternion(Cos(0.5 * angle), 0.0, 0.0,
                                     Sin(0.5 * angle));
}

// Expects `actual` to equal (`x`, `y`, `z`) within double rounding.
void ExpectNear(const Vectord<World>& actual, double x, double y, double z) {
  EXPECT_NEAR(actual.x(), x, 1e-12);
  EXPECT_NEAR(actual.y(), y, 1e-12);
  EXPECT_NEAR(actual.z(), z, 1e-12);
}

// A quaternion is normalized as it is made. The quaternion 2 is the
// identity. A quarter turn about Z with every number tripled still carries
// +X to +Y.
TEST(RotationTest, IsNormalizedAsItIsMade) {
  EXPECT_EQ(ObjectToWorld::OfQuaternion(2.0, 0.0, 0.0, 0.0), ObjectToWorld());
  const Vectord<Object> along_x(1.0, 0.0, 0.0);
  const double half = 0.5 * std::numbers::sqrt2;
  ExpectNear(ObjectToWorld::OfQuaternion(3.0 * half, 0.0, 0.0, 3.0 * half)
                 .AsTransform()(along_x),
             0.0, 1.0, 0.0);
}

// The zero quaternion, which has no length to divide by, is the identity.
TEST(RotationTest, TakesTheZeroQuaternionAsTheIdentity) {
  EXPECT_EQ(ObjectToWorld::OfQuaternion(0.0, 0.0, 0.0, 0.0), ObjectToWorld());
}

// The quarter turn about Z, from its quaternion, turns the plane z = 0.
// It carries +X to +Y and leaves +Z where it is.
TEST(RotationTest, CarriesXToYByAQuarterTurnAboutZ) {
  const Transformd<Object, World> turn = AboutZ(kQuarterTurn).AsTransform();
  ExpectNear(turn(Vectord<Object>(1.0, 0.0, 0.0)), 0.0, 1.0, 0.0);
  ExpectNear(turn(Vectord<Object>(0.0, 0.0, 1.0)), 0.0, 0.0, 1.0);
}

// A rotation made from an axis and an angle turns about that axis. A
// quarter turn about +Z carries +X to +Y.
TEST(RotationTest, TurnsAboutAnAxis) {
  const ObjectToWorld turn = ObjectToWorld::AboutAxis(
      Directiond<Object>::FromUnit({0.0, 0.0, 1.0}), kQuarterTurn);
  ExpectNear(turn.AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)), 0.0, 1.0, 0.0);
}

// Slerp moves at a constant rate along the arc. Half-way from no turn to a
// quarter turn is the eighth turn, which carries +X to (cos 45°, sin 45°, 0).
TEST(RotationTest, SlerpsHalfWayAlongTheArc) {
  const ObjectToWorld half = Slerp(ObjectToWorld(), AboutZ(kQuarterTurn), 0.5);
  const double cosine = std::cos(0.25 * std::numbers::pi);
  ExpectNear(half.AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)), cosine, cosine,
             0.0);
}

// Slerp takes the shorter arc. The quarter turn given as −q still gives the
// eighth turn half-way.
TEST(RotationTest, SlerpsAlongTheShorterArc) {
  // −q is the same rotation as q. Its quaternion lies across the sphere
  // from the identity's.
  const double half = std::sin(0.25 * std::numbers::pi);
  const ObjectToWorld negated =
      ObjectToWorld::OfQuaternion(-half, 0.0, 0.0, -half);
  const double cosine = std::cos(0.25 * std::numbers::pi);
  ExpectNear(Slerp(ObjectToWorld(), negated, 0.5)
                 .AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)),
             cosine, cosine, 0.0);
}

}  // namespace
}  // namespace umbra::base::math
