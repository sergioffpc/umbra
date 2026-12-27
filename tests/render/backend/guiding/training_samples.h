// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The samples that the reader's tests and benchmarks train Open PGL's fields
// on, through the Open PGL bridge (include/umbra/base/bridge/openpgl/field.h):
// a room lit through a window, whose lobes are of every width up to a κ of
// about 1,500, and a box lit by a small bright spot, whose lobes are far
// narrower. The same seed gives the same samples.

#pragma once

#include <cstddef>
#include <numbers>
#include <vector>

#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding::testing {

// The density per steradian of a field that sends bounces the same way in
// every direction: 1 over the 4π steradians of the sphere.
inline constexpr float kUniformDensity =
    1.0F / (4.0F * std::numbers::pi_v<float>);

// `count` samples of a room of 10 m × 3 m × 10 m, lit through a window of
// 1 m × 1 m in the wall x = 0. Each sample lies on a wall, the floor or the
// ceiling. A fifth of them see the window, which sends light of 50, and the
// rest see another point of the room, which sends a dim light that varies.
[[nodiscard]] std::vector<base::bridge::openpgl::Sample> RoomWithAWindow(
    std::size_t count, unsigned seed);

// The cosine of the angle within which a small bright spot lies, seen from
// every point: about a quarter of a degree around +y.
inline constexpr float kSpotCosine = 0.99999F;

// The direction at the angle of cosine `cosine` from +y, and at the angle
// `turn`, in radians, around it.
[[nodiscard]] base::math::Directionf<base::math::World> AroundUp(float cosine,
                                                                 float turn);

// `count` samples at points of a box of 10 m on each side, lit by a small
// bright spot far above. Light of 1,000 comes from within kSpotCosine of +y,
// and light of 0.01 from everywhere else. Half the directions are drawn inside
// the spot, and half over the whole sphere. Each sample's density is that of
// the mix of the two.
[[nodiscard]] std::vector<base::bridge::openpgl::Sample> SmallBrightSpot(
    std::size_t count, unsigned seed);

}  // namespace umbra::render::backend::guiding::testing

UMBRA_ASSUME_NONNULL_END
