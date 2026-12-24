// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// An instance: one place where a mesh or a light is shown in the world. A scene
// holds a tree once, and shows it a thousand times by a thousand transforms.
// include/umbra/render/frontend/delegate/instancer.h explains instances, and
// how they come from the scene.
//
// The transforms follow the conventions of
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

// A placement in the world of something whose own coordinate space is `Space`
// (include/umbra/base/math/spaces.h):
//
// - a mesh, in its object space;
// - a light, in its light space;
// - a camera, in its camera space. A GPU device uploads the transforms of a
//   camera by the same code as those of an instance. The Camera view itself has
//   no Placement.
template <typename Space>
struct Placement {
  // Its transform to the world, one per motion sample: one when it stands still
  // while the shutter is open, and two or more when it moves.
  std::span<const base::math::Transformd<Space, base::math::World>> to_world;
  // Values of its own, at the rate kConstant, such as a color for this tree
  // alone. Each stands in for the mesh's primvar of the same name. A light's
  // placement has none.
  std::span<const Primvar> primvars;
};

// A placement of a prototype, which is a mesh.
using Instance = Placement<base::math::Object>;
// A placement of a light.
using LightInstance = Placement<base::math::Light>;

// Is the tag of the instances of a prototype or of a light. They are counted in
// 64 bits.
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
