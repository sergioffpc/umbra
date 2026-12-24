// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a CPU device writes in the log about each prim of a commit. It says what
// happened to the BVH of each prototype and light, the tree of boxes over its
// geometry (src/device/cpu/trace.h). It logs as the device component, at trace
// level. The render delegate logs the figures of the whole commit, at debug
// level (include/umbra/contract/metric/commit_figures.h).
//
// A BVH was one of these (include/umbra/device/memory/accel_update.h says
// when):
//
// - built, for a new prim;
// - kept;
// - refitted, with how many refits in a row, such as "refitted, 3 of 8";
// - rebuilt, and why;
// - dropped, with its prim.
//
// A last line says how many instances the TLAS holds, the tree over everything
// in the world.

#pragma once

#include <span>
#include <string_view>

#include "held.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::cpu::internal {

// Logs, as the device `name`, the BVH of each prototype of `removed` that
// `held` holds. The commit drops these BVHs.
void LogDropped(std::string_view name, const Held& held,
                std::span<const contract::prim::PrototypeId> removed);

// Logs, as the device `name`, what the commit of `changes` built into
// `held`. It logs each prototype and shaped light added or updated, and the
// TLAS. It costs nothing past one check when trace logging of the device
// component is off.
void LogCommit(std::string_view name, const Held& held,
               const contract::prim::ChangeSet& changes);

}  // namespace umbra::device::cpu::internal

UMBRA_ASSUME_NONNULL_END
