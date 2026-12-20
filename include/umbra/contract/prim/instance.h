// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An instance: a placement of a prototype or of a light in the world.
//
// Read in the units and conventions of render data: see
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <cstdint>
#include <span>
#include <tuple>

#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/primvar.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// A placement in the world of what is defined in `Space`. It places one of:
//
// - a prototype, defined in its object space;
// - a light, defined in its own space;
// - a camera, where a device places a camera as it places an instance.
template <typename Space>
struct Placement {
  // Its transform, one per motion sample. It has more than one only when it
  // moves.
  std::span<const base::math::Transformd<Space, base::math::World>> to_world;
  // Its own primvars, constant, one value each. Each one takes the place of
  // the prototype's primvar of the same name. A light's placement has none.
  std::span<const Primvar> primvars;
};

// A placement of a prototype.
using Instance = Placement<base::math::Object>;
// A placement of a light.
using LightInstance = Placement<base::math::Light>;

// Is the tag of the placements of a prototype or of a light: its instances.
// A host counts them in 64 bits, as it holds them.
struct Placed {
  using Rep = std::uint64_t;
};

// An instance's position among the instances of what it places.
using InstanceIndex = base::quantity::Index<Placed>;
// How many instances place a prototype or a light.
using InstanceCount = base::quantity::Count<Placed>;

// The members of a placement, in order (see
// include/umbra/contract/prim/members.h).
template <typename Space>
[[nodiscard]] inline auto Members(const Placement<Space>& placement) {
  const auto& [to_world, primvars] = placement;
  return std::tie(to_world, primvars);
}

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
