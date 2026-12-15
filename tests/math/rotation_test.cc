// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the rotations of include/umbra/math/rotation.h on values worked by
// hand: a quaternion is normalized as it is made, so q and 2q are the same
// rotation, and the zero quaternion is the identity; the quarter turn about
// Z, from its quaternion or from its axis and angle, carries +X to +Y, for
// row vectors; slerp half-way between no turn and a quarter turn is the
// eighth turn, and takes the shorter arc when the end is given as −q.

#include "umbra/math/rotation.h"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>

#include "umbra/core/quantity.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/trigonometry.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

using ObjectToWorld = Rotationd<Object, World>;

// A quarter turn.
constexpr core::Radians<double> kQuarterTurn(0.5 * std::numbers::pi);

// The rotation by `angle` about +Z: cos(θ/2) + sin(θ/2) k.
ObjectToWorld AboutZ(core::Radians<double> angle) {
  return ObjectToWorld::OfQuaternion(Cos(0.5 * angle), 0.0, 0.0,
                                     Sin(0.5 * angle));
}

// Expects `actual` to equal (`x`, `y`, `z`) within double rounding.
void ExpectNear(const Vectord<World>& actual, double x, double y, double z) {
  EXPECT_NEAR(actual.x(), x, 1e-12);
  EXPECT_NEAR(actual.y(), y, 1e-12);
  EXPECT_NEAR(actual.z(), z, 1e-12);
}

TEST(RotationTest, IsNormalizedAsItIsMade) {
  EXPECT_EQ(ObjectToWorld::OfQuaternion(2.0, 0.0, 0.0, 0.0), ObjectToWorld());
  const Vectord<Object> along_x(1.0, 0.0, 0.0);
  const double half = 0.5 * std::numbers::sqrt2;
  ExpectNear(ObjectToWorld::OfQuaternion(3.0 * half, 0.0, 0.0, 3.0 * half)
                 .AsTransform()(along_x),
             0.0, 1.0, 0.0);
}

TEST(RotationTest, TakesTheZeroQuaternionAsTheIdentity) {
  EXPECT_EQ(ObjectToWorld::OfQuaternion(0.0, 0.0, 0.0, 0.0), ObjectToWorld());
}

TEST(RotationTest, CarriesXToYByAQuarterTurnAboutZ) {
  const Transformd<Object, World> turn = AboutZ(kQuarterTurn).AsTransform();
  ExpectNear(turn(Vectord<Object>(1.0, 0.0, 0.0)), 0.0, 1.0, 0.0);
  ExpectNear(turn(Vectord<Object>(0.0, 0.0, 1.0)), 0.0, 0.0, 1.0);
}

TEST(RotationTest, TurnsAboutAnAxis) {
  const ObjectToWorld turn = ObjectToWorld::AboutAxis(
      Directiond<Object>::FromUnit({0.0, 0.0, 1.0}), kQuarterTurn);
  ExpectNear(turn.AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)), 0.0, 1.0, 0.0);
}

TEST(RotationTest, SlerpsHalfWayAlongTheArc) {
  const ObjectToWorld half = Slerp(ObjectToWorld(), AboutZ(kQuarterTurn), 0.5);
  const double cosine = std::cos(0.25 * std::numbers::pi);
  ExpectNear(half.AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)), cosine, cosine,
             0.0);
}

TEST(RotationTest, SlerpsAlongTheShorterArc) {
  // −q for the quarter turn: the same rotation, its quaternion across the
  // sphere from the identity's.
  const double half = std::sin(0.25 * std::numbers::pi);
  const ObjectToWorld negated =
      ObjectToWorld::OfQuaternion(-half, 0.0, 0.0, -half);
  const double cosine = std::cos(0.25 * std::numbers::pi);
  ExpectNear(Slerp(ObjectToWorld(), negated, 0.5)
                 .AsTransform()(Vectord<Object>(1.0, 0.0, 0.0)),
             cosine, cosine, 0.0);
}

}  // namespace
}  // namespace umbra::math
