// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of where a ray leaves a surface (see include/umbra/math/reach.h).
//
// The offset must count the numbers that round, and nothing else. It counts the
// numbers a transform adds up even when they cancel, as for an object modeled
// far from its own origin and moved back. It does not count how wide a floor
// is.
//
// tests/device/cpu_device_test.cc checks what the offset is for: rays that do
// not meet the surface they leave, from a millimeter to the size of a planet.

#include "umbra/math/reach.h"

#include <gtest/gtest.h>

#include <limits>

#include "umbra/math/box.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

// The box of 2 m about `center` on every axis.
Boxf<Object> BoxAbout(float center) {
  return {{center - 1.0F, center - 1.0F, center - 1.0F},
          {center + 1.0F, center + 1.0F, center + 1.0F}};
}

TEST(ReachTest, CountsWhatCancels) {
  const Reach near =
      ReachOf(BoxAbout(0.0F), Transformd<Object, World>::Translation(0, 5, 0));
  EXPECT_FLOAT_EQ(near.x(), 1.0F);
  EXPECT_FLOAT_EQ(near.y(), 6.0F);
  // Modeled a kilometer away and moved back: the same place, and not the same
  // rounding.
  const Reach far = ReachOf(
      BoxAbout(1000.0F), Transformd<Object, World>::Translation(0, -1000, 0));
  EXPECT_FLOAT_EQ(far.x(), 1001.0F);
  EXPECT_FLOAT_EQ(far.y(), 2001.0F);
}

TEST(ReachTest, GrowsWithTheTransform) {
  const Reach scaled =
      ReachOf(BoxAbout(0.0F), Transformd<Object, World>::Scaling(3, -2, 0));
  EXPECT_FLOAT_EQ(scaled.x(), 3.0F);
  EXPECT_FLOAT_EQ(scaled.y(), 2.0F);
  EXPECT_FLOAT_EQ(scaled.z(), 0.0F);
  const Reach sum = scaled + Reach(Pointf<World>(-1.0F, 1.0F, -4.0F));
  EXPECT_FLOAT_EQ(sum.x(), 4.0F);
  EXPECT_FLOAT_EQ(sum.z(), 4.0F);
  const Reach larger = Larger(scaled, Reach(Pointf<World>(-9.0F, 1.0F, 0.5F)));
  EXPECT_FLOAT_EQ(larger.x(), 9.0F);
  EXPECT_FLOAT_EQ(larger.y(), 2.0F);
  EXPECT_FLOAT_EQ(larger.z(), 0.5F);
}

// A floor a hundred kilometers wide at a height of 1 m: the offset is that of
// its height.
TEST(OffSurfaceTest, CountsOnlyWhatLiesAcrossTheSurface) {
  const Reach reach(Pointf<World>(1e5F, 1.0F, 1e5F));
  const Normalf<World> up = Normalf<World>::Along({0.0F, 1.0F, 0.0F});
  const Pointf<World> above =
      OffSurface(Pointf<World>(10.0F, 0.0F, 20.0F), up, reach);
  EXPECT_EQ(above.x(), 10.0F);
  EXPECT_EQ(above.z(), 20.0F);
  EXPECT_FLOAT_EQ(above.y(),
                  kRoundings * std::numeric_limits<float>::epsilon());
  const Pointf<World> below =
      OffSurface(Pointf<World>(10.0F, 0.0F, 20.0F), -up, reach);
  EXPECT_EQ(below.y(), -above.y());
}

}  // namespace
}  // namespace umbra::math
