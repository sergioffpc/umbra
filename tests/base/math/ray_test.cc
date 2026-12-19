// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the ray parameter of include/umbra/base/math/ray.h. The ray parameter
// counts lengths of the ray's direction.
//
// At compile time, the parameter gives a distance only along a direction of
// unit length. It does not mix with meters. At run time, the parameter
// scales the ray's direction. Along a direction of unit length, it is the
// distance in meters.

#include "umbra/base/math/ray.h"

#include <gtest/gtest.h>

#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::base::math {
namespace {

// Whether DistanceAlong compiles for a ray whose direction is a `T`.
template <typename T>
concept HasDistance = requires(T direction, RayParameter<float> parameter) {
  DistanceAlong(direction, parameter);
};

static_assert(HasDistance<Directionf<World>>);
static_assert(!HasDistance<Vectorf<World>>);

// Whether `left < right` compiles.
template <typename Left, typename Right>
concept Compares = requires(Left left, Right right) { left < right; };

static_assert(Compares<RayParameter<float>, RayParameter<float>>);
static_assert(!Compares<RayParameter<float>, quantity::Meters<float>>);

// The ray parameter counts lengths of the ray's direction. A parameter of 3
// times the direction (0, 0, 2) is the vector (0, 0, 6).
TEST(RayParameterTest, CountsLengthsOfTheDirection) {
  const Vectorf<World> direction(0.0F, 0.0F, 2.0F);
  EXPECT_EQ(RayParameter<float>(3.0F) * direction,
            Vectorf<World>(0.0F, 0.0F, 6.0F));
}

// Along a direction of unit length, the ray parameter is the distance in
// meters. A parameter of 3 is 3 m, and 3 m is a parameter of 3.
TEST(RayParameterTest, IsTheDistanceAlongADirection) {
  const Directionf<World> direction =
      Directionf<World>::FromUnit({0.0F, 1.0F, 0.0F});
  EXPECT_EQ(DistanceAlong(direction, RayParameter<float>(3.0F)),
            quantity::Meters<float>(3.0F));
  EXPECT_EQ(ParameterAt(direction, quantity::Meters<float>(3.0F)),
            RayParameter<float>(3.0F));
}

}  // namespace
}  // namespace umbra::base::math
