// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules for a prototype: a triangle mesh with the instances that place it
// (include/umbra/contract/prim/prototype.h). The rules make sure that its
// arrays fit together.
//
// The problem. A mesh is not one array but many, and they refer to each other
// by position. For example, a square is one polygon of 4 points, cut into 2
// triangles:
//
//   3 ┌───────┐ 2      points          0, 1, 2, 3
//     │     ╱ │        triangles       (0, 1, 2) and (0, 2, 3)
//     │   ╱   │        source faces    0 and 0: both come from polygon 0
//     │ ╱     │
//   0 └───────┘ 1
//
// Each triangle names its 3 points by their positions. If a triangle named
// point 4, a device would read past the end of the points. So no index may
// reach the length of what it indexes.
//
// Primvars. A primvar is a named value on the surface, such as its color
// (include/umbra/contract/prim/primvar.h). Its rate says how often the value is
// given, and so how many values there must be:
//
//   rate          values                          for the square
//   constant      one or more, for the mesh       1 or more
//   per face      one per source face             1
//   per vertex    one per point                   4
//   per corner    any number, and 3 indices       6 indices, each
//                 per triangle that choose them   below the number of values
//
// Two ways to give a prototype. A change set adds a prototype whole, and then
// all of its arrays are at hand. Or it updates a prototype in part, and gives
// only the members that its change flags name
// (include/umbra/contract/prim/change_set.h). The members given must then fit
// those that the prototype keeps. The check no longer has those, but it
// recorded their sizes (src/device/validation/check_state.h).

#pragma once

#include <span>
#include <string>
#include <string_view>

#include "check_result.h"
#include "check_state.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

// How messages name a prototype, by id and path:
// "prototype 3 (/World/Car/Body)".
std::string PrototypeName(const contract::prim::Prototype& prototype);

// Checks the instances of `owner`, the name of a prototype or of a light. There
// is at least one. Each has a transform per motion sample, at least one and
// aligned, and only constant primvars.
template <typename Space>
Checked CheckInstances(
    std::span<const contract::prim::Placement<Space>> instances,
    std::string_view owner);

// Checks a prototype added whole. `materials` are the materials held once the
// ids of the change set are applied. The points come first, since the rest is
// counted against them. Then come the triangles, normals, primvars, materials
// and instances.
Checked CheckPrototype(const contract::prim::Prototype& prototype,
                       const Materials& materials);

// Checks an updated prototype against `held`, its record. `materials` are as in
// CheckPrototype. The rules, in the order they are checked:
// 1. The update names the path that the prototype is held under.
// 2. Its flags make sense together.
// 3. It gives no member that its flags do not name.
// 4. Its points and triangles are right, and fit those that it keeps.
// 5. Its primvars, materials and instances, when given, are right.
Checked CheckUpdate(const contract::prim::UpdatedPrototype& updated,
                    const PrototypeRecord& held, const Materials& materials);

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
