// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the 2D values of include/umbra/math/plane.h. At compile time: two
// points do not add, and values of two planes do not mix. At run time, on
// values worked by hand: the difference of two points is a vector, a point
// plus a vector is a point, vectors add and scale, a vector's length is its
// Euclidean norm, and a point of the unit square is told from one outside.

#include "umbra/math/plane.h"

#include <gtest/gtest.h>

#include "umbra/math/spaces.h"

namespace umbra::math {
namespace {

// Whether `left + right` compiles.
template <typename Left, typename Right>
concept Addable =
    requires(const Left& left, const Right& right) { left + right; };

static_assert(!Addable<Point2f<Screen>, Point2f<Screen>>);
static_assert(Addable<Point2f<Screen>, Vector2f<Screen>>);
static_assert(!Addable<Point2f<Screen>, Vector2f<Raster>>);
static_assert(!Addable<Vector2f<Lens>, Vector2f<UnitSquare>>);

TEST(PlaneTest, GivesTheVectorBetweenTwoPoints) {
  EXPECT_EQ(Point2f<Raster>(3.0F, 5.0F) - Point2f<Raster>(1.0F, 1.0F),
            Vector2f<Raster>(2.0F, 4.0F));
}

TEST(PlaneTest, MovesAPointByAVector) {
  EXPECT_EQ(Point2f<Screen>(1.0F, -1.0F) + Vector2f<Screen>(0.5F, 2.0F),
            Point2f<Screen>(1.5F, 1.0F));
}

TEST(PlaneTest, AddsAndScalesVectors) {
  EXPECT_EQ(Vector2d<Lens>(1.0, 2.0) + Vector2d<Lens>(3.0, -4.0),
            Vector2d<Lens>(4.0, -2.0));
  EXPECT_EQ(2.0 * Vector2d<Lens>(1.0, -3.0), Vector2d<Lens>(2.0, -6.0));
}

TEST(PlaneTest, GivesAVectorsLength) {
  EXPECT_DOUBLE_EQ(Length(Vector2d<Raster>(3.0, 4.0)), 5.0);
}

TEST(PlaneTest, TellsAPointOfTheUnitSquare) {
  EXPECT_TRUE(IsWithinUnit(Point2f<UnitSquare>(0.0F, 1.0F)));
  EXPECT_FALSE(IsWithinUnit(Point2f<UnitSquare>(0.5F, 1.5F)));
  EXPECT_FALSE(IsWithinUnit(Point2f<UnitSquare>(-0.5F, 0.5F)));
}

}  // namespace
}  // namespace umbra::math
