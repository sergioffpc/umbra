// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the ray's parameter of include/umbra/math/ray.h. At compile time:
// it gives a distance only along a direction of unit length, and does not
// mix with meters. At run time: it counts lengths of the ray's direction,
// and along a direction of unit length it is the distance in meters.

#include "umbra/math/ray.h"

#include <gtest/gtest.h>

#include "umbra/core/quantity.h"
#include "umbra/math/direction.h"
#include "umbra/math/spaces.h"
#include "umbra/math/values.h"

namespace umbra::math {
namespace {

// Whether a distance is given along a ray whose direction is a `T`.
template <typename T>
concept HasDistance = requires(T direction, RayParameter<float> parameter) {
  DistanceAlong(direction, parameter);
};

static_assert(HasDistance<Directionf<World>>);
static_assert(!HasDistance<Vectorf<World>>);

// Whether a `Left` and a `Right` compare.
template <typename Left, typename Right>
concept Compares = requires(Left left, Right right) { left < right; };

static_assert(Compares<RayParameter<float>, RayParameter<float>>);
static_assert(!Compares<RayParameter<float>, core::Meters<float>>);

TEST(RayParameterTest, CountsLengthsOfTheDirection) {
  const Vectorf<World> direction(0.0F, 0.0F, 2.0F);
  EXPECT_EQ(RayParameter<float>(3.0F) * direction,
            Vectorf<World>(0.0F, 0.0F, 6.0F));
}

TEST(RayParameterTest, IsTheDistanceAlongADirection) {
  const Directionf<World> direction =
      Directionf<World>::FromUnit({0.0F, 1.0F, 0.0F});
  EXPECT_EQ(DistanceAlong(direction, RayParameter<float>(3.0F)),
            core::Meters<float>(3.0F));
  EXPECT_EQ(ParameterAt(direction, core::Meters<float>(3.0F)),
            RayParameter<float>(3.0F));
}

}  // namespace
}  // namespace umbra::math
