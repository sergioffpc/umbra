// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests where a ray starts when it leaves a surface
// (include/umbra/base/math/reach.h). It starts a little off the surface, so
// that it does not meet the surface it leaves. How far off depends on how much
// the surface's point may have been rounded.
//
// The offset counts the numbers that round, and nothing else. It counts the
// numbers a transform adds up, even when they cancel. An object modeled far
// from its own origin and moved back is such a case. The offset does not count
// how wide a floor is.
//
// tests/device/cpu/cpu_device_test.cc checks what the offset is for. A ray does
// not meet the surface it leaves, at scales from a millimeter to a planet.

#include "umbra/base/math/reach.h"

#include <gtest/gtest.h>

#include <limits>

#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"

namespace umbra::base::math {
namespace {

// Gives the box of 2 m about `center` on every axis.
Boxf<Object> BoxAbout(float center) {
  return {{center - 1.0F, center - 1.0F, center - 1.0F},
          {center + 1.0F, center + 1.0F, center + 1.0F}};
}

// A reach counts the magnitudes a transform adds up, even when they cancel.
// A box about the origin, moved up 5 m, reaches 1 m in x and 6 m in y. A
// box about 1000 m, moved back by 1000 m, sits in the same place. Its reach
// is 1001 m in x and 2001 m in y.
TEST(ReachTest, CountsWhatCancels) {
  const Reach near =
      ReachOf(BoxAbout(0.0F), Transformd<Object, World>::Translation(0, 5, 0));
  EXPECT_FLOAT_EQ(near.x().Value(), 1.0F);
  EXPECT_FLOAT_EQ(near.y().Value(), 6.0F);
  // The box is modeled a kilometer away and moved back. It sits in the same
  // place, but its rounding is not the same.
  const Reach far = ReachOf(
      BoxAbout(1000.0F), Transformd<Object, World>::Translation(0, -1000, 0));
  EXPECT_FLOAT_EQ(far.x().Value(), 1001.0F);
  EXPECT_FLOAT_EQ(far.y().Value(), 2001.0F);
}

// A reach grows with the magnitudes of the transform, and reaches combine.
// A scale of (3, −2, 0) gives a reach of (3, 2, 0). A sum adds reaches axis
// by axis, and Larger keeps the larger reach on each axis.
TEST(ReachTest, GrowsWithTheTransform) {
  const Reach scaled =
      ReachOf(BoxAbout(0.0F), Transformd<Object, World>::Scaling(3, -2, 0));
  EXPECT_FLOAT_EQ(scaled.x().Value(), 3.0F);
  EXPECT_FLOAT_EQ(scaled.y().Value(), 2.0F);
  EXPECT_FLOAT_EQ(scaled.z().Value(), 0.0F);
  const Reach sum = scaled + Reach(Pointf<World>(-1.0F, 1.0F, -4.0F));
  EXPECT_FLOAT_EQ(sum.x().Value(), 4.0F);
  EXPECT_FLOAT_EQ(sum.z().Value(), 4.0F);
  const Reach larger = Larger(scaled, Reach(Pointf<World>(-9.0F, 1.0F, 0.5F)));
  EXPECT_FLOAT_EQ(larger.x().Value(), 9.0F);
  EXPECT_FLOAT_EQ(larger.y().Value(), 2.0F);
  EXPECT_FLOAT_EQ(larger.z().Value(), 0.5F);
}

// The offset counts only the reach along the surface's normal. The floor is
// 100 km wide, at a height of 1 m. Its offset is that of its 1 m height,
// on either side.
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
}  // namespace umbra::base::math
