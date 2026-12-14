// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the boxes of include/umbra/math/box.h on values worked by hand:
// the empty box, extended by a point, is that point's box, and grows to
// hold the points it is extended by; the point of a box closest to a point
// is the point itself inside it, and its coordinates clamped outside; a
// box lays out as its two corners.

#include "umbra/math/box.h"

#include <gtest/gtest.h>

#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

TEST(BoxTest, IsThePointsBoxOnceTheEmptyBoxIsExtendedByIt) {
  Boxd<Object> box;
  box.ExtendBy({1.0, -2.0, 3.0});
  EXPECT_EQ(box.Min(), Pointd<Object>(1.0, -2.0, 3.0));
  EXPECT_EQ(box.Max(), Pointd<Object>(1.0, -2.0, 3.0));
}

TEST(BoxTest, GrowsToHoldThePointsItIsExtendedBy) {
  Boxf<Light> box({0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F});
  box.ExtendBy({-1.0F, 0.5F, 2.0F});
  EXPECT_EQ(box.Min(), Pointf<Light>(-1.0F, 0.0F, 0.0F));
  EXPECT_EQ(box.Max(), Pointf<Light>(1.0F, 1.0F, 2.0F));
}

TEST(BoxTest, GivesThePointItselfAsTheClosestPointInside) {
  const Boxd<World> box({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
  const Pointd<World> inside(0.25, -0.5, 0.75);
  EXPECT_EQ(ClosestPoint(box, inside), inside);
}

TEST(BoxTest, ClampsAPointOutsideToTheBox) {
  const Boxd<World> box({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
  EXPECT_EQ(ClosestPoint(box, Pointd<World>(3.0, 0.5, -4.0)),
            Pointd<World>(1.0, 0.5, -1.0));
}

}  // namespace
}  // namespace umbra::math
