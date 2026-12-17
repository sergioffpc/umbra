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

// A placement in the world of what is defined in `Space`. It places one of:
//
// - a prototype, defined in its object space;
// - a light, defined in its own space;
// - a camera, where a device places a camera as it places an instance.
template <typename Space>
struct Placement {
  // Its transform, one per motion sample. It has more than one only when it
  // moves.
  std::span<const math::Transformd<Space, math::World>> to_world;
  // Its own primvars, constant, one value each. Each one takes the place of
  // the prototype's primvar of the same name. A light's placement has none.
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
