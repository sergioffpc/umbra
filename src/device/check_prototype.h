// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules that a prototype's content keeps. A prototype is added whole, or
// updated in the members that its change flags name.

#pragma once

#include <span>
#include <string>
#include <string_view>

#include "check_result.h"
#include "check_state.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::internal {

// How messages name a prototype, by id and path:
// "prototype 3 (/World/Car/Body)".
std::string PrototypeName(const Prototype& prototype);

// Checks the placements of `owner`, a prototype or a light. There is at
// least one placement, and each is valid.
template <typename Space>
Checked CheckInstances(std::span<const Placement<Space>> instances,
                       std::string_view owner);

// Checks a prototype added whole, against the materials held once the
// change set's ids are applied. It checks the points first, since the rest
// is counted against them. Then it checks the triangles, normals, primvars,
// materials and instances.
Checked CheckPrototype(const Prototype& prototype, const Materials& materials);

// Checks an updated prototype against what the check holds of it. It checks
// the same path, valid flags, and only the members that the flags name. Then
// it checks the prototype's shape and the values it gives.
Checked CheckUpdate(const UpdatedPrototype& updated,
                    const PrototypeRecord& held, const Materials& materials);

}  // namespace umbra::device::internal

UMBRA_ASSUME_NONNULL_END
