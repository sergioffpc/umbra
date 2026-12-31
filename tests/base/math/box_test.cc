// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks boxes with their sides along the axes
// (include/umbra/base/math/box.h) on values worked by hand:
//
// - The empty box, extended by a point, is that point's box.
// - A box grows to hold the points it is extended by.
// - The point of a box closest to a point inside is that point itself.
// - The point closest to a point outside has each coordinate brought into the
//   box's range on that axis.

#include "umbra/base/math/box.h"

#include <gtest/gtest.h>

#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

// The empty box, extended by a point, holds that point alone. Extended by
// (1, −2, 3), its corners are both (1, −2, 3).
TEST(BoxTest, IsThePointsBoxOnceTheEmptyBoxIsExtendedByIt) {
  Boxd<Object> box;
  box.ExtendBy({1.0, -2.0, 3.0});
  EXPECT_EQ(box.Min(), Pointd<Object>(1.0, -2.0, 3.0));
  EXPECT_EQ(box.Max(), Pointd<Object>(1.0, -2.0, 3.0));
}

// A box grows just enough to hold a point it is extended by. The unit box,
// extended by (−1, 0.5, 2), runs from (−1, 0, 0) to (1, 1, 2).
TEST(BoxTest, GrowsToHoldThePointsItIsExtendedBy) {
  Boxf<Light> box({0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F});
  box.ExtendBy({-1.0F, 0.5F, 2.0F});
  EXPECT_EQ(box.Min(), Pointf<Light>(-1.0F, 0.0F, 0.0F));
  EXPECT_EQ(box.Max(), Pointf<Light>(1.0F, 1.0F, 2.0F));
}

// The closest point of a box to a point inside it is the point itself.
// The case is a point inside the box from −1 to 1 on each axis.
TEST(BoxTest, GivesThePointItselfAsTheClosestPointInside) {
  const Boxd<World> box({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
  const Pointd<World> inside(0.25, -0.5, 0.75);
  EXPECT_EQ(ClosestPoint(box, inside), inside);
}

// The closest point of a box to a point outside it clamps each coordinate
// to the box. In the box from −1 to 1, (3, 0.5, −4) clamps to (1, 0.5, −1).
TEST(BoxTest, ClampsAPointOutsideToTheBox) {
  const Boxd<World> box({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
  EXPECT_EQ(ClosestPoint(box, Pointd<World>(3.0, 0.5, -4.0)),
            Pointd<World>(1.0, 0.5, -1.0));
}

}  // namespace
}  // namespace umbra::base::math
