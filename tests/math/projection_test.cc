// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the projections of include/umbra/math/projection.h on values
// worked by hand: a perspective projection divides by the depth it puts in
// w; a transform composed before a projection projects as the two applied
// in turn; the numbers come out row by row as they went in; the default is
// the identity.

#include "umbra/math/projection.h"

#include <gtest/gtest.h>

#include <array>

#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

// The projection (x, y, z) ↦ (x, y, z) / (−z): w = −z, the distance in
// front of the camera along its −Z axis.
Projectiond<Camera> DivideByDepth() {
  const std::array<double, 16> numbers{
      1.0, 0.0, 0.0, 0.0,   //
      0.0, 1.0, 0.0, 0.0,   //
      0.0, 0.0, 1.0, -1.0,  //
      0.0, 0.0, 0.0, 0.0,
  };
  return Projectiond<Camera>::FromRows(numbers);
}

TEST(ProjectionTest, DividesByTheDepthItPutsInW) {
  const Pointd<Ndc> image = DivideByDepth()(Pointd<Camera>(1.0, 3.0, -2.0));
  EXPECT_DOUBLE_EQ(image.x(), 0.5);
  EXPECT_DOUBLE_EQ(image.y(), 1.5);
  EXPECT_DOUBLE_EQ(image.z(), -1.0);
}

TEST(ProjectionTest, ComposesWithATransformBeforeIt) {
  const auto world_to_camera =
      Transformd<World, Camera>::Translation(0.0, 0.0, -4.0);
  const Projectiond<World> world_to_ndc = world_to_camera * DivideByDepth();
  const Pointd<World> point(2.0, 2.0, 0.0);
  EXPECT_EQ(world_to_ndc(point), DivideByDepth()(world_to_camera(point)));
  EXPECT_DOUBLE_EQ(world_to_ndc(point).x(), 0.5);
}

TEST(ProjectionTest, GivesItsNumbersRowByRow) {
  EXPECT_EQ(DivideByDepth().Rows(), (std::array<double, 16>{
                                        1.0,
                                        0.0,
                                        0.0,
                                        0.0,  //
                                        0.0,
                                        1.0,
                                        0.0,
                                        0.0,  //
                                        0.0,
                                        0.0,
                                        1.0,
                                        -1.0,  //
                                        0.0,
                                        0.0,
                                        0.0,
                                        0.0,
                                    }));
  EXPECT_EQ(RowMajor<float>(DivideByDepth()).at(11), -1.0F);
}

TEST(ProjectionTest, IsTheIdentityByDefault) {
  const Pointd<Ndc> image = Projectiond<World>()(Pointd<World>(1.0, 2.0, 3.0));
  EXPECT_EQ(image, Pointd<Ndc>(1.0, 2.0, 3.0));
}

}  // namespace
}  // namespace umbra::math
