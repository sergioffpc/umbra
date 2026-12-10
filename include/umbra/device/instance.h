// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An instance: a placement of a prototype or of a light in the world.
//
// Read in the units and conventions of render data: see
// include/umbra/device/render_data.h.

#pragma once

#include <span>
#include <tuple>

#include "umbra/core/safety.h"
#include "umbra/device/primvar.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// A placement in the world of what is defined in `Space`: of a prototype,
// in its object space, of a light, in its own, or, where a device places
// a camera as it places an instance, of a camera.
template <typename Space>
struct Placement {
  // Its transform, one per motion sample: more than one only when it moves.
  std::span<const math::Transformd<Space, math::World>> to_world;
  // Its own primvars, constant, one value each: they take the place of the
  // prototype's of the same name. A light's has none.
  std::span<const Primvar> primvars;
};

// A placement of a prototype.
using Instance = Placement<math::Object>;
// A placement of a light.
using LightInstance = Placement<math::Light>;

// The members of a placement, in order (see include/umbra/device/members.h).
template <typename Space>
[[nodiscard]] inline auto Members(const Placement<Space>& placement) {
  const auto& [to_world, primvars] = placement;
  return std::tie(to_world, primvars);
}

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
